// d3dx9_42: shader compile, constant tables, input semantics, texture helpers.
//
// D3DXCompileShader serves the game's fixed set of run-time shaders from
// bytecode assembled by tools/scripts/sm3asm.py. ID3DXConstantTable is built
// from a shader's CTAB block and works for any SM1-3 bytecode, including the
// precompiled shader packs.
#if defined(__SWITCH2__)
#include "recomp/experiments.h"
#include "visual_toggles.h"
#include "recomp/performance_mode.h"
#endif
#include <d3d9.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <atomic>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../guest_com.h"
#include "../d3d9/shader_bytecode.h"
#include "../d3d9/capture.h"
#include "../d3d9/frame_window.h"
#include "skinned_ambient.h"
#include "../d3d9/decal_depth.h"
#include "effect_value.h"

namespace shim {
void* d3d9_host(uint32_t proxy);
static std::atomic<unsigned> pause_text_budget{0};
void trace_pause_text() {
    pause_text_budget.store(128);
    rt::log("effect: pause text probe armed");
}
}

using namespace shim;

namespace {

struct BuiltinShader {
    const char* function;
    const char* profile;
    const uint32_t* words;
    uint32_t count;
};
#include "builtin_shaders.inc"

// D3D_OK, D3DERR_INVALIDCALL and E_FAIL come from d3d9.h.

// ---- ID3DXBuffer ----

struct BufferData {
    uint32_t data, size;
};
std::mutex g_mu;
std::unordered_map<uint32_t, BufferData> g_buffers;

uint32_t buf_pointer(X86*, const Args& a) {
    std::lock_guard lk(g_mu);
    return g_buffers[a[0]].data;
}
uint32_t buf_size(X86*, const Args& a) {
    std::lock_guard lk(g_mu);
    return g_buffers[a[0]].size;
}

uint32_t buffer_vtable() {
    static uint32_t vt = make_vtable({&COM_FN<2, com_qi_self>, &COM_FN<0, com_addref>, &COM_FN<0, com_release>,
                                      &COM_FN<0, buf_pointer>, &COM_FN<0, buf_size>});
    return vt;
}

uint32_t new_buffer(const void* data, uint32_t size) {
    const uint32_t o = new_object(buffer_vtable(), 0);
    const uint32_t mem = rt::heap_alloc(size ? size : 4);
    if (data) std::memcpy(rt::host_ptr(mem), data, size);
    std::lock_guard lk(g_mu);
    g_buffers[o] = BufferData{mem, size};
    return o;
}

// ---- ID3DXConstantTable ----

enum RegSet : uint16_t { RS_BOOL = 0, RS_INT4 = 1, RS_FLOAT4 = 2, RS_SAMPLER = 3 };
enum Class : uint16_t { C_SCALAR = 0, C_VECTOR = 1, C_MATRIX_ROWS = 2, C_MATRIX_COLUMNS = 3, C_OBJECT = 4, C_STRUCT = 5 };

struct Constant {
    std::string name;
    uint32_t guest_name = 0;  // name string inside the guest CTAB copy
    uint16_t set, reg, count;
    uint16_t cls, type, rows, cols, elements, members;
    // Effect CTABs and preshaders belong to a single immutable parameter layout.
    uint32_t parameter_index = ~0u, texture_index = ~0u;
    bool resolved = false;
    uint32_t default_value = 0;  // guest pointer, 0 if none
};

struct Table {
    bool pixel = false;
    uint32_t ctab = 0, ctab_size = 0;  // guest copy of the CTAB body
    uint32_t creator = 0, version = 0;
    std::vector<Constant> constants;
};
std::unordered_map<uint32_t, Table> g_tables;

// Handles: 0xFFD00000 | constant << 10 | element+1 (0 = whole constant).
constexpr uint32_t kHandleBase = 0xFFD00000;
uint32_t make_handle(uint32_t ci, uint32_t elem_plus1) { return kHandleBase | (ci << 10) | elem_plus1; }

// Resolves a handle, which may also be a guest pointer to a constant's name.
const Constant* resolve(const Table& t, uint32_t h, uint32_t* element) {
    *element = 0;
    if ((h & 0xFFF00000) == kHandleBase) {
        const uint32_t ci = (h >> 10) & 0x3FF;
        if (ci >= t.constants.size()) return nullptr;
        if (h & 0x3FF) *element = (h & 0x3FF);
        return &t.constants[ci];
    }
    if (!h) return nullptr;
    const char* name = rt::host_str(h);
    for (const Constant& c : t.constants)
        if (c.name == name || (name[0] == '$' && c.name == name + 1)) return &c;
    return nullptr;
}

uint32_t regs_per_element(const Constant& c) {
    switch (c.cls) {
        case C_MATRIX_ROWS: return c.rows;
        case C_MATRIX_COLUMNS: return c.cols;
        default: return 1;
    }
}

bool parse_ctab(uint32_t function, Table& t) {
    const uint32_t version = rd32(function);
    t.pixel = (version >> 16) == 0xFFFF;
    for (uint32_t p = function + 4;; ) {
        const uint32_t tok = rd32(p);
        if (tok == 0x0000FFFF) break;
        if ((tok & 0xFFFF) == 0xFFFE) {
            const uint32_t size = tok >> 16;
            if (rd32(p + 4) == 0x42415443) {  // 'CTAB'
                const uint32_t body = p + 8, bytes = (size - 1) * 4;
                t.ctab = rt::heap_alloc(bytes);
                std::memcpy(rt::host_ptr(t.ctab), rt::host_ptr(body), bytes);
                t.ctab_size = bytes;
                const uint32_t b = t.ctab;
                t.creator = b + rd32(b + 4);
                t.version = rd32(b + 8);
                const uint32_t n = rd32(b + 12), info = b + rd32(b + 16);
                for (uint32_t i = 0; i < n; ++i) {
                    const uint32_t ci = info + 20 * i;
                    Constant c;
                    c.guest_name = b + rd32(ci);
                    c.name = rt::host_str(c.guest_name);
                    c.set = rd16(ci + 4);
                    c.reg = rd16(ci + 6);
                    c.count = rd16(ci + 8);
                    const uint32_t ti = b + rd32(ci + 12);
                    c.cls = rd16(ti);
                    c.type = rd16(ti + 2);
                    c.rows = rd16(ti + 4);
                    c.cols = rd16(ti + 6);
                    c.elements = rd16(ti + 8);
                    c.members = rd16(ti + 10);
                    c.default_value = rd32(ci + 16) ? b + rd32(ci + 16) : 0;
                    t.constants.push_back(std::move(c));
                }
                return true;
            }
            p += 4 + size * 4;
            continue;
        }
        // Only comments precede the first instruction that matters here.
        if ((tok & 0xFFFF) != 0xFFFE) break;
    }
    return false;
}

Table* table_of(uint32_t obj) {
    auto it = g_tables.find(obj);
    return it == g_tables.end() ? nullptr : &it->second;
}

// Uploads float registers for a constant (FLOAT4 set) or converts for INT/BOOL.
void upload(const Table& t, uint32_t device, const Constant& c, uint32_t first_reg_offset,
            const std::vector<float>& regs /* 4 floats per register */) {
    auto* dev = static_cast<IDirect3DDevice9*>(d3d9_host(device));
    static const bool log = std::getenv("FEAR2_LOG_CTAB") != nullptr;
    if (log)
        rt::log("ctab upload %s set %u reg %u+%u n %zu dev %p: %g %g %g %g", c.name.c_str(), c.set, c.reg, first_reg_offset,
                regs.size() / 4, static_cast<void*>(dev), regs.size() > 0 ? regs[0] : 0.0, regs.size() > 1 ? regs[1] : 0.0,
                regs.size() > 2 ? regs[2] : 0.0, regs.size() > 3 ? regs[3] : 0.0);
    if (!dev || regs.empty()) return;
    const uint32_t nregs = uint32_t(regs.size() / 4);
    if (first_reg_offset >= c.count) return;
    const uint32_t n = std::min<uint32_t>(nregs, c.count - first_reg_offset);
    const uint32_t reg = c.reg + first_reg_offset;
    switch (c.set) {
        case RS_FLOAT4:
            if (t.pixel) dev->SetPixelShaderConstantF(reg, regs.data(), n);
            else dev->SetVertexShaderConstantF(reg, regs.data(), n);
            break;
        case RS_INT4: {
            std::vector<int> iv(regs.size());
            for (size_t i = 0; i < regs.size(); ++i) iv[i] = int(regs[i]);
            if (t.pixel) dev->SetPixelShaderConstantI(reg, iv.data(), n);
            else dev->SetVertexShaderConstantI(reg, iv.data(), n);
            break;
        }
        case RS_BOOL: {
            std::vector<BOOL> bv(n);
            for (uint32_t i = 0; i < n; ++i) bv[i] = regs[i * 4] != 0.0f;
            if (t.pixel) dev->SetPixelShaderConstantB(reg, bv.data(), n);
            else dev->SetVertexShaderConstantB(reg, bv.data(), n);
            break;
        }
        default: break;
    }
}

// Packs `count` values of the constant's own shape from a flat float array
// (row-major per element), following D3DX's register layout rules.
std::vector<float> pack(const Constant& c, const float* data, uint32_t nfloats) {
    std::vector<float> regs;
    const uint32_t per = std::max<uint32_t>(1, c.rows) * std::max<uint32_t>(1, c.cols);
    const uint32_t elements = std::max<uint32_t>(1, nfloats / per);
    for (uint32_t e = 0; e < elements; ++e) {
        const float* m = data + e * per;
        if (c.cls == C_MATRIX_ROWS) {
            for (uint32_t r = 0; r < c.rows; ++r) {
                float v[4] = {};
                for (uint32_t k = 0; k < c.cols && k < 4; ++k) v[k] = m[r * c.cols + k];
                regs.insert(regs.end(), v, v + 4);
            }
        } else if (c.cls == C_MATRIX_COLUMNS) {
            for (uint32_t k = 0; k < c.cols; ++k) {
                float v[4] = {};
                for (uint32_t r = 0; r < c.rows && r < 4; ++r) v[r] = m[r * c.cols + k];
                regs.insert(regs.end(), v, v + 4);
            }
        } else {
            float v[4] = {};
            for (uint32_t k = 0; k < per && k < 4; ++k) v[k] = m[k];
            regs.insert(regs.end(), v, v + 4);
        }
    }
    return regs;
}

// Matrices arrive as D3DXMATRIX (4x4 row-major); reduce to rows x cols.
std::vector<float> matrices(const Constant& c, const float* m4, uint32_t count, bool transpose) {
    std::vector<float> flat;
    for (uint32_t e = 0; e < count; ++e) {
        const float* m = m4 + 16 * e;
        for (uint32_t r = 0; r < std::max<uint32_t>(1, c.rows); ++r)
            for (uint32_t k = 0; k < std::max<uint32_t>(1, c.cols); ++k)
                flat.push_back(transpose ? m[k * 4 + r] : m[r * 4 + k]);
    }
    return flat;
}

uint32_t set_floats(const Args& a, const std::vector<float>& flat) {
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    if (!t) return D3DERR_INVALIDCALL;
    uint32_t elem = 0;
    const Constant* c = resolve(*t, a[2], &elem);
    if (!c) return D3DERR_INVALIDCALL;
    const uint32_t offset = elem ? (elem - 1) * regs_per_element(*c) : 0;
    upload(*t, a[1], *c, offset, pack(*c, flat.data(), uint32_t(flat.size())));
    return D3D_OK;
}

const float* fptr(uint32_t g) { return reinterpret_cast<const float*>(rt::host_ptr(g)); }
float bits_to_float(uint32_t v) { float f; std::memcpy(&f, &v, 4); return f; }

uint32_t ct_buffer_pointer(X86*, const Args& a) {
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    return t ? t->ctab : 0;
}
uint32_t ct_buffer_size(X86*, const Args& a) {
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    return t ? t->ctab_size : 0;
}
uint32_t ct_get_desc(X86*, const Args& a) {  // (D3DXCONSTANTTABLE_DESC*)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    if (!t || !a[1]) return D3DERR_INVALIDCALL;
    wr32(a[1], t->creator);
    wr32(a[1] + 4, t->version);
    wr32(a[1] + 8, uint32_t(t->constants.size()));
    return D3D_OK;
}
uint32_t ct_get_constant_desc(X86*, const Args& a) {  // (handle, D3DXCONSTANT_DESC*, UINT* count)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    if (!t) return D3DERR_INVALIDCALL;
    uint32_t elem = 0;
    const Constant* c = resolve(*t, a[1], &elem);
    if (!c) return D3DERR_INVALIDCALL;
    if (a[2]) {
        const uint32_t d = a[2];
        wr32(d + 0, c->guest_name);
        wr32(d + 4, c->set);
        wr32(d + 8, c->reg + (elem ? (elem - 1) * regs_per_element(*c) : 0));
        wr32(d + 12, elem ? regs_per_element(*c) : c->count);
        wr32(d + 16, c->cls);
        wr32(d + 20, c->type);
        wr32(d + 24, c->rows);
        wr32(d + 28, c->cols);
        wr32(d + 32, elem ? 1 : c->elements);
        wr32(d + 36, c->members);
        wr32(d + 40, uint32_t(c->rows) * c->cols * 4 * (elem ? 1 : std::max<uint32_t>(1, c->elements)));
        wr32(d + 44, c->default_value);
    }
    if (a[3]) wr32(a[3], 1);
    return D3D_OK;
}
uint32_t ct_get_sampler_index(X86*, const Args& a) {
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    uint32_t elem = 0;
    const Constant* c = t ? resolve(*t, a[1], &elem) : nullptr;
    const uint32_t r = c && c->set == RS_SAMPLER ? c->reg + (elem ? elem - 1 : 0) : 0xFFFFFFFF;
    if (std::getenv("FEAR2_LOG_CTAB"))
        rt::log("ctab %08X GetSamplerIndex(%08X) -> %s = %d", a[0], a[1], c ? c->name.c_str() : "?", int(r));
    return r;
}
uint32_t ct_get_constant(X86*, const Args& a) {  // (parent, index)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    if (!t || a[1] || a[2] >= t->constants.size()) return 0;  // struct members are not supported
    return make_handle(a[2], 0);
}
uint32_t ct_get_constant_by_name(X86*, const Args& a) {  // (parent, name)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    if (!t || !a[2]) return 0;
    const char* name = rt::host_str(a[2]);
    uint32_t r = 0;
    for (uint32_t i = 0; i < t->constants.size() && !r; ++i)
        if (t->constants[i].name == name || (name[0] == '$' && t->constants[i].name == name + 1)) r = make_handle(i, 0);
    if (std::getenv("FEAR2_LOG_CTAB")) rt::log("ctab %08X GetConstantByName(%08X, %s) -> %08X", a[0], a[1], name, r);
    return r;
}
uint32_t ct_get_constant_element(X86*, const Args& a) {  // (handle, index)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    if (!t) return 0;
    uint32_t elem = 0;
    const Constant* c = resolve(*t, a[1], &elem);
    if (!c || a[2] >= std::max<uint32_t>(1, c->elements)) return 0;
    return make_handle(uint32_t(c - t->constants.data()), a[2] + 1);
}
uint32_t ct_set_defaults(X86*, const Args& a) {  // (device)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    if (!t) return D3DERR_INVALIDCALL;
    for (const Constant& c : t->constants) {
        if (!c.default_value || c.set == RS_SAMPLER) continue;
        std::vector<float> regs(size_t(c.count) * 4);
        std::memcpy(regs.data(), fptr(c.default_value), regs.size() * 4);
        upload(*t, a[1], c, 0, regs);
    }
    return D3D_OK;
}
uint32_t ct_set_value(X86*, const Args& a) {  // (device, handle, data, bytes)
    const float* d = fptr(a[3]);
    return set_floats(a, std::vector<float>(d, d + a[4] / 4));
}
uint32_t ct_set_bool(X86*, const Args& a) { return set_floats(a, {a[3] ? 1.0f : 0.0f}); }
uint32_t ct_set_int(X86*, const Args& a) { return set_floats(a, {float(int32_t(a[3]))}); }
uint32_t ct_set_float(X86*, const Args& a) { return set_floats(a, {bits_to_float(a[3])}); }
uint32_t ct_set_bool_array(X86*, const Args& a) {
    std::vector<float> v;
    for (uint32_t i = 0; i < a[4]; ++i) v.push_back(rd32(a[3] + 4 * i) ? 1.0f : 0.0f);
    return set_floats(a, v);
}
uint32_t ct_set_int_array(X86*, const Args& a) {
    std::vector<float> v;
    for (uint32_t i = 0; i < a[4]; ++i) v.push_back(float(int32_t(rd32(a[3] + 4 * i))));
    return set_floats(a, v);
}
uint32_t ct_set_float_array(X86*, const Args& a) {
    const float* d = fptr(a[3]);
    return set_floats(a, std::vector<float>(d, d + a[4]));
}
uint32_t ct_set_vector(X86*, const Args& a) {  // (device, handle, D3DXVECTOR4*)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    uint32_t elem = 0;
    const Constant* c = t ? resolve(*t, a[2], &elem) : nullptr;
    if (!c) return D3DERR_INVALIDCALL;
    const float* d = fptr(a[3]);
    std::vector<float> regs(d, d + 4);
    upload(*t, a[1], *c, elem ? elem - 1 : 0, regs);
    return D3D_OK;
}
uint32_t ct_set_vector_array(X86*, const Args& a) {  // (device, handle, D3DXVECTOR4*, count)
    std::lock_guard lk(g_mu);
    Table* t = table_of(a[0]);
    uint32_t elem = 0;
    const Constant* c = t ? resolve(*t, a[2], &elem) : nullptr;
    if (!c) return D3DERR_INVALIDCALL;
    const float* d = fptr(a[3]);
    upload(*t, a[1], *c, elem ? elem - 1 : 0, std::vector<float>(d, d + 4 * a[4]));
    return D3D_OK;
}
uint32_t set_matrices(const Args& a, uint32_t count, bool transpose, bool pointers) {
    Constant c;
    {
        std::lock_guard lk(g_mu);
        Table* t = table_of(a[0]);
        uint32_t elem = 0;
        const Constant* p = t ? resolve(*t, a[2], &elem) : nullptr;
        if (!p) return D3DERR_INVALIDCALL;
        c = *p;
    }
    std::vector<float> m4(16 * size_t(count));
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t src = pointers ? rd32(a[3] + 4 * i) : a[3] + 64 * i;
        std::memcpy(&m4[16 * i], fptr(src), 64);
    }
    return set_floats(a, matrices(c, m4.data(), count, transpose));
}
uint32_t ct_set_matrix(X86*, const Args& a) { return set_matrices(a, 1, false, false); }
uint32_t ct_set_matrix_array(X86*, const Args& a) { return set_matrices(a, a[4], false, false); }
uint32_t ct_set_matrix_ptr_array(X86*, const Args& a) { return set_matrices(a, a[4], false, true); }
uint32_t ct_set_matrix_t(X86*, const Args& a) { return set_matrices(a, 1, true, false); }
uint32_t ct_set_matrix_t_array(X86*, const Args& a) { return set_matrices(a, a[4], true, false); }
uint32_t ct_set_matrix_t_ptr_array(X86*, const Args& a) { return set_matrices(a, a[4], true, true); }

uint32_t table_vtable() {
    static uint32_t vt = make_vtable({
        &COM_FN<2, com_qi_self>, &COM_FN<0, com_addref>, &COM_FN<0, com_release>,
        &COM_FN<0, ct_buffer_pointer>, &COM_FN<0, ct_buffer_size>,
        &COM_FN<1, ct_get_desc>, &COM_FN<3, ct_get_constant_desc>, &COM_FN<1, ct_get_sampler_index>,
        &COM_FN<2, ct_get_constant>, &COM_FN<2, ct_get_constant_by_name>, &COM_FN<2, ct_get_constant_element>,
        &COM_FN<1, ct_set_defaults>, &COM_FN<4, ct_set_value>, &COM_FN<3, ct_set_bool>, &COM_FN<4, ct_set_bool_array>,
        &COM_FN<3, ct_set_int>, &COM_FN<4, ct_set_int_array>, &COM_FN<3, ct_set_float>, &COM_FN<4, ct_set_float_array>,
        &COM_FN<3, ct_set_vector>, &COM_FN<4, ct_set_vector_array>, &COM_FN<3, ct_set_matrix>,
        &COM_FN<4, ct_set_matrix_array>, &COM_FN<4, ct_set_matrix_ptr_array>, &COM_FN<3, ct_set_matrix_t>,
        &COM_FN<4, ct_set_matrix_t_array>, &COM_FN<4, ct_set_matrix_t_ptr_array>,
    });
    return vt;
}

uint32_t new_constant_table(uint32_t function) {
    Table t;
    if (!parse_ctab(function, t)) return 0;
    const uint32_t o = new_object(table_vtable(), 0);
    std::lock_guard lk(g_mu);
    g_tables[o] = std::move(t);
    return o;
}


struct Pixel { uint8_t r, g, b, a; };

uint32_t pixel_bytes(uint32_t fmt) {
    switch (fmt) {
        case 20: return 3; // R8G8B8
        case 21: case 22: case 32: case 33: return 4;
        case 23: case 24: case 25: case 26: case 51: return 2;
        case 28: case 50: return 1;
        default: return 0;
    }
}

bool decode_pixel(uint32_t fmt, const uint8_t* p, Pixel& c) {
    c = Pixel{0, 0, 0, 255};
    switch (fmt) {
        case 20: c.b=p[0]; c.g=p[1]; c.r=p[2]; return true;
        case 21: c.b=p[0]; c.g=p[1]; c.r=p[2]; c.a=p[3]; return true;
        case 22: c.b=p[0]; c.g=p[1]; c.r=p[2]; return true;
        case 32: c.r=p[0]; c.g=p[1]; c.b=p[2]; c.a=p[3]; return true;
        case 33: c.r=p[0]; c.g=p[1]; c.b=p[2]; return true;
        case 23: {
            const uint16_t v=uint16_t(p[0] | (uint16_t(p[1]) << 8));
            c.r=uint8_t((((v >> 11) & 31) * 255 + 15) / 31);
            c.g=uint8_t((((v >> 5) & 63) * 255 + 31) / 63);
            c.b=uint8_t(((v & 31) * 255 + 15) / 31); return true;
        }
        case 24: case 25: {
            const uint16_t v=uint16_t(p[0] | (uint16_t(p[1]) << 8));
            c.r=uint8_t((((v >> 10) & 31) * 255 + 15) / 31);
            c.g=uint8_t((((v >> 5) & 31) * 255 + 15) / 31);
            c.b=uint8_t(((v & 31) * 255 + 15) / 31);
            if (fmt==25) c.a=(v & 0x8000) ? 255 : 0;
            return true;
        }
        case 26: {
            const uint16_t v=uint16_t(p[0] | (uint16_t(p[1]) << 8));
            c.a=uint8_t(((v >> 12) & 15) * 17); c.r=uint8_t(((v >> 8) & 15) * 17);
            c.g=uint8_t(((v >> 4) & 15) * 17); c.b=uint8_t((v & 15) * 17); return true;
        }
        case 28: c.a=p[0]; c.r=c.g=c.b=255; return true;
        case 50: c.r=c.g=c.b=p[0]; return true;
        case 51: c.r=c.g=c.b=p[0]; c.a=p[1]; return true;
        default: return false;
    }
}

bool encode_pixel(uint32_t fmt, uint8_t* p, const Pixel& c) {
    auto q=[](uint8_t v, uint32_t n) { return (uint32_t(v) * n + 127) / 255; };
    switch (fmt) {
        case 20: p[0]=c.b; p[1]=c.g; p[2]=c.r; return true;
        case 21: p[0]=c.b; p[1]=c.g; p[2]=c.r; p[3]=c.a; return true;
        case 22: p[0]=c.b; p[1]=c.g; p[2]=c.r; p[3]=255; return true;
        case 32: p[0]=c.r; p[1]=c.g; p[2]=c.b; p[3]=c.a; return true;
        case 33: p[0]=c.r; p[1]=c.g; p[2]=c.b; p[3]=255; return true;
        case 23: { const uint16_t v=uint16_t((q(c.r,31)<<11)|(q(c.g,63)<<5)|q(c.b,31)); p[0]=uint8_t(v); p[1]=uint8_t(v>>8); return true; }
        case 24: case 25: { const uint16_t v=uint16_t(((fmt==25 && c.a>=128)?0x8000:0)|(q(c.r,31)<<10)|(q(c.g,31)<<5)|q(c.b,31)); p[0]=uint8_t(v); p[1]=uint8_t(v>>8); return true; }
        case 26: { const uint16_t v=uint16_t((q(c.a,15)<<12)|(q(c.r,15)<<8)|(q(c.g,15)<<4)|q(c.b,15)); p[0]=uint8_t(v); p[1]=uint8_t(v>>8); return true; }
        case 28: p[0]=c.a; return true;
        case 50: p[0]=uint8_t((uint32_t(c.r)+c.g+c.b)/3); return true;
        case 51: p[0]=uint8_t((uint32_t(c.r)+c.g+c.b)/3); p[1]=c.a; return true;
        default: return false;
    }
}

struct RectI { int32_t left, top, right, bottom; };
RectI guest_rect(uint32_t p, RectI fallback) {
    if (!p) return fallback;
    return RectI{int32_t(rd32(p)), int32_t(rd32(p+4)), int32_t(rd32(p+8)), int32_t(rd32(p+12))};
}
struct BoxI { int32_t left, top, front, right, bottom, back; };
BoxI guest_box(uint32_t p, BoxI fallback) {
    if (!p) return fallback;
    // D3DBOX memory layout: Left, Top, Right, Bottom, Front, Back.
    return BoxI{int32_t(rd32(p)), int32_t(rd32(p+4)), int32_t(rd32(p+16)),
                int32_t(rd32(p+8)), int32_t(rd32(p+12)), int32_t(rd32(p+20))};
}

constexpr uint32_t kEffectTechnique = 0xFFF10001u;
constexpr uint32_t kEffectParameter = 0xFFF30001u;
constexpr uint32_t kEffectHandleMagic = 0x45465848u;
constexpr uint32_t kEffectMaxItems = 16384;
std::mutex g_effect_mu;
std::atomic<bool> g_effect_method_logged[79]{};
uint32_t g_effect_create_count = 0;
// ---- Effect preshaders ----
// FXC moves constant expressions that only depend on effect parameters (half
// texel offsets, 1/size, exposure scales...) out of the shader into a CPU-side
// "preshader": a PRES comment block in the shader bytecode holding its own
// CTAB (inputs = effect parameters), CLIT (double literals) and FXLC (code).
// The registers it writes are absent from the shader's own CTAB, so without
// evaluating it they keep whatever an earlier shader left there.
struct PresArg {
    uint32_t table = 0, offset = 0;
    bool relative = false;
    uint32_t index_table = 0, index_offset = 0;
};
struct PresIns {
    uint32_t op = 0, comps = 0;
    bool scalar = false;
    std::vector<PresArg> in;
    PresArg out;
};
struct Preshader {
    std::vector<float> literals;
    std::vector<Constant> inputs;  // CTAB: effect parameters -> input registers
    std::vector<PresIns> code;
    uint32_t input_regs = 0, temp_comps = 0, output_regs = 0;
};

std::vector<Constant> parse_ctab_body(uint32_t b) {
    std::vector<Constant> out;
    const uint32_t n = rd32(b + 12), info = b + rd32(b + 16);
    for (uint32_t i = 0; i < n && i < 4096; ++i) {
        const uint32_t ci = info + 20 * i;
        Constant c;
        c.name = rt::host_str(b + rd32(ci));
        c.set = rd16(ci + 4);
        c.reg = rd16(ci + 6);
        c.count = rd16(ci + 8);
        const uint32_t ti = b + rd32(ci + 12);
        c.cls = rd16(ti);
        c.type = rd16(ti + 2);
        c.rows = rd16(ti + 4);
        c.cols = rd16(ti + 6);
        c.elements = rd16(ti + 8);
        c.members = rd16(ti + 10);
        out.push_back(std::move(c));
    }
    return out;
}

// Returns null when the shader has no preshader (or it cannot be parsed).
std::shared_ptr<Preshader> parse_preshader(uint32_t function) {
    if (!function) return nullptr;
    constexpr uint32_t kPRES = 0x53455250, kCTAB = 0x42415443, kCLIT = 0x54494C43, kFXLC = 0x434C5846;
    for (uint32_t p = function + 4, guard = 0; guard < 4096; ++guard) {
        const uint32_t tok = rd32(p);
        if ((tok & 0xFFFF) != 0xFFFE) break;  // past the leading comments
        const uint32_t size = tok >> 16;
        if (rd32(p + 4) == kPRES) {
            auto pres = std::make_shared<Preshader>();
            const uint32_t end = p + 4 + size * 4;
            bool have_code = false;
            for (uint32_t q = p + 12; q + 4 <= end;) {  // skip 'PRES' and the FX version token
                const uint32_t t = rd32(q);
                if (t == 0x0000FFFF) break;
                if ((t & 0xFFFF) != 0xFFFE) { q += 4; continue; }
                const uint32_t sz = t >> 16, tag = rd32(q + 4), body = q + 8;
                if (tag == kCTAB) {
                    pres->inputs = parse_ctab_body(body);
                } else if (tag == kCLIT) {
                    const uint32_t n = std::min<uint32_t>(rd32(body), 4096);
                    for (uint32_t i = 0; i < n; ++i) {
                        double d;
                        std::memcpy(&d, rt::host_ptr(body + 4 + 8 * i), 8);
                        pres->literals.push_back(float(d));
                    }
                } else if (tag == kFXLC) {
                    const uint32_t n = std::min<uint32_t>(rd32(body), 4096);
                    uint32_t r = body + 4;
                    const uint32_t limit = body + (sz - 1) * 4;
                    auto read_arg = [&](PresArg& a) {
                        if (rd32(r)) {
                            a.relative = true;
                            a.index_table = rd32(r + 4);
                            a.index_offset = rd32(r + 8);
                            r += 8;
                        }
                        a.table = rd32(r + 4);
                        a.offset = rd32(r + 8);
                        r += 12;
                    };
                    for (uint32_t i = 0; i < n && r + 8 <= limit; ++i) {
                        PresIns ins;
                        const uint32_t code = rd32(r), inputs = rd32(r + 4);
                        r += 8;
                        ins.op = (code >> 20) & 0x7FF;
                        ins.scalar = (code & 0x80000000u) != 0;
                        ins.comps = code & 0xFFFF;
                        if (inputs > 4 || ins.comps > 64) return nullptr;
                        ins.in.resize(inputs);
                        for (PresArg& a : ins.in) read_arg(a);
                        read_arg(ins.out);
                        pres->code.push_back(std::move(ins));
                    }
                    have_code = true;
                }
                q += 4 + sz * 4;
            }
            if (!have_code) return nullptr;
            for (const Constant& c : pres->inputs) pres->input_regs = std::max<uint32_t>(pres->input_regs, c.reg + c.count);
            for (const PresIns& ins : pres->code) {
                auto grow = [&](const PresArg& a, uint32_t comps) {
                    if (a.table == 7) pres->temp_comps = std::max(pres->temp_comps, a.offset + comps);
                    if (a.table == 4) pres->output_regs = std::max(pres->output_regs, (a.offset + comps + 3) / 4);
                };
                for (const PresArg& a : ins.in) grow(a, ins.comps);
                grow(ins.out, ins.op == 0x500 ? 1 : ins.comps);
            }
            return pres;
        }
        p += 4 + size * 4;
    }
    return nullptr;
}

// Runs a preshader. `inputs` holds 4 floats per input register; returns the
// float constants it writes (4 per register) and which registers were written.
void run_preshader(const Preshader& pres, const std::vector<float>& inputs, std::vector<float>& out,
                   std::vector<bool>& written, std::vector<float>& temps) {
    temps.assign(std::max<uint32_t>(pres.temp_comps, 4) + 64, 0.0f);
    out.assign(size_t(pres.output_regs) * 4 + 4, 0.0f);
    written.assign(pres.output_regs + 1, false);
    auto fetch = [&](uint32_t table, uint32_t offset) -> float {
        switch (table) {
            case 1: return offset < pres.literals.size() ? pres.literals[offset] : 0.0f;
            case 2: return offset < inputs.size() ? inputs[offset] : 0.0f;
            case 4: return offset < out.size() ? out[offset] : 0.0f;
            case 7: return offset < temps.size() ? temps[offset] : 0.0f;
            default: return 0.0f;
        }
    };
    auto resolve = [&](const PresArg& a, uint32_t comp) {
        uint32_t off = a.offset + comp;
        if (a.relative) off += uint32_t(std::max(0.0f, std::floor(fetch(a.index_table, a.index_offset)))) * 4;
        return off;
    };
    auto get = [&](const PresArg& a, uint32_t comp) { return fetch(a.table, resolve(a, comp)); };
    auto set = [&](const PresArg& a, uint32_t comp, float v) {
        const uint32_t off = resolve(a, comp);
        if (a.table == 7 && off < temps.size()) temps[off] = v;
        else if (a.table == 4 && off < out.size()) { out[off] = v; if (off / 4 < written.size()) written[off / 4] = true; }
    };
    static std::atomic<int> unknown_reports{0};
    for (const PresIns& ins : pres.code) {
        const uint32_t n = ins.comps;
        auto arg = [&](uint32_t k, uint32_t j) { return get(ins.in[k], ins.scalar && k == 0 ? 0 : j); };
        if (ins.op == 0x500) {  // dot
            float s = 0;
            for (uint32_t j = 0; j < n; ++j) s += arg(0, j) * arg(1, j);
            set(ins.out, 0, s);
            continue;
        }
        for (uint32_t j = 0; j < n; ++j) {
            const float a = ins.in.size() > 0 ? arg(0, j) : 0.0f;
            const float b = ins.in.size() > 1 ? arg(1, j) : 0.0f;
            const float c = ins.in.size() > 2 ? arg(2, j) : 0.0f;
            float r;
            switch (ins.op) {
                case 0x100: r = a; break;                                   // mov
                case 0x101: r = -a; break;                                  // neg
                case 0x103: r = a == 0.0f ? INFINITY : 1.0f / a; break;     // rcp
                case 0x104: r = a - std::floor(a); break;                   // frc
                case 0x105: r = std::exp2(a); break;                        // exp
                case 0x106: r = a == 0.0f ? -INFINITY : std::log2(std::fabs(a)); break;  // log
                case 0x107: r = a == 0.0f ? INFINITY : 1.0f / std::sqrt(std::fabs(a)); break;  // rsq
                case 0x108: r = std::sin(a); break;
                case 0x109: r = std::cos(a); break;
                case 0x10A: r = std::asin(a); break;
                case 0x10B: r = std::acos(a); break;
                case 0x10C: r = std::atan(a); break;
                case 0x130: r = std::floor(a); break;
                case 0x131: r = std::ceil(a); break;
                case 0x200: r = std::min(a, b); break;
                case 0x201: r = std::max(a, b); break;
                case 0x202: r = a < b ? 1.0f : 0.0f; break;                 // lt
                case 0x203: r = a >= b ? 1.0f : 0.0f; break;                // ge
                case 0x204: r = a + b; break;
                case 0x205: r = a * b; break;
                case 0x206: r = std::atan2(a, b); break;
                case 0x208: r = b == 0.0f ? INFINITY : a / b; break;        // div
                case 0x300: r = a >= 0.0f ? b : c; break;                   // cmp
                case 0x301: r = a != 0.0f ? b : c; break;                   // movc
                case 0x502: r = 0.0f; break;                                // noise
                default:
                    if (unknown_reports++ < 16) rt::log("preshader: unknown opcode %03X", ins.op);
                    r = 0.0f;
                    break;
            }
            set(ins.out, j, r);
        }
    }
}

struct EffectSnapshot;
struct RegisterPlan;
struct EffectPassShaders {
    bool layout_checked = false;
    std::shared_ptr<const RegisterPlan> layout;
    d3d9::DepthPass depth_pass = d3d9::DepthPass::None;
    bool snapshot_checked = false;
    std::shared_ptr<EffectSnapshot> snapshot;
    IDirect3DPixelShader9* ambient_pixel = nullptr;
    size_t sampler_count = 0, float_count = 0;
    IDirect3DVertexShader9* vertex = nullptr;
    IDirect3DPixelShader9* pixel = nullptr;
    uint32_t vertex_offset = 0, vertex_bytes = 0;
    uint32_t pixel_offset = 0, pixel_bytes = 0;
    uint32_t vertex_guest = 0, pixel_guest = 0;
    Table vertex_ctab, pixel_ctab;
    bool has_vertex_ctab = false, has_pixel_ctab = false;
    bool preshaders_parsed = false;
    // Measurement only: registers packed by this pass's previous CommitChanges.
    std::vector<float> last_commit;
    std::shared_ptr<Preshader> vertex_pres, pixel_pres;
};
// The effect format stores sampler, sampler1D, sampler2D, sampler3D
// and samplerCUBE as consecutive object types.
constexpr bool sampler_type(uint32_t type) { return type >= 10 && type <= 14; }
struct EffectShaders {
    std::shared_ptr<EffectSnapshot> restoring;
    // Merged restore plans for multi-pass techniques, indexed by technique.
    std::vector<std::shared_ptr<EffectSnapshot>> multi;
    std::vector<uint8_t> multi_checked;
    IDirect3DStateBlock9* saved = nullptr;
    IDirect3DDevice9* device = nullptr;
    IDirect3DVertexShader9* vertex = nullptr;
    IDirect3DPixelShader9* pixel = nullptr;
    uint32_t vertex_offset = 0, vertex_bytes = 0;
    uint32_t pixel_offset = 0, pixel_bytes = 0;
    uint32_t vertex_guest = 0, pixel_guest = 0;
    std::vector<EffectPassShaders> pass_shaders;
};
std::unordered_map<uint32_t, EffectShaders> g_effects;

struct EffectState {
    uint32_t operation = 0, index = 0, object_id = 0xFFFFFFFFu, value = 0;
    std::string reference_name;
};
struct RenderCommand { uint32_t type, value, operation; };
struct SamplerCommand { uint32_t type, value; };
struct EffectParam : d3d9::EffectValue {
    std::string name, semantic, full_name;
    uint32_t cls = 0, type = 0, rows = 0, columns = 0, elements = 0;
    uint32_t annotations = 0, members = 0, flags = 0, bytes = 0;
    uint32_t parent = 0xFFFFFFFFu, handle = 0, guest_name = 0, guest_semantic = 0;
    std::vector<uint32_t> children;
    std::vector<EffectState> sampler_states;
    std::vector<SamplerCommand> sampler_commands;
    bool annotation = false;                     // an annotation, not a parameter
    uint32_t string_object = 0xFFFFFFFFu;        // string value: effect object id
    std::vector<uint32_t> annotation_list;       // param indices of its annotations
};
struct EffectPass {
    std::string name;
    uint32_t annotations = 0, technique = 0, handle = 0, guest_name = 0;
    uint32_t vertex_object = 0xFFFFFFFFu, pixel_object = 0xFFFFFFFFu;
    uint32_t vertex_offset = 0, pixel_offset = 0;
    std::vector<EffectState> states;
    std::vector<RenderCommand> render_commands;
    std::vector<uint32_t> annotation_list;
};
struct EffectTechnique {
    std::string name;
    uint32_t annotations = 0, handle = 0, guest_name = 0;
    std::vector<uint32_t> passes;
    std::vector<uint32_t> annotation_list;
};
struct EffectMeta {
    bool gfx = false;
    bool glyph_pass = false;
    uint32_t object = 0, source = 0, source_length = 0, current_technique = 0, active_pass = 0xFFFFFFFFu;
    bool parsed = false, parse_valid = true;
    uint32_t parse_cursor = 0, parse_failure_code = 0, parse_failure_offset = 0;
    uint32_t expected_params = 0, expected_techniques = 0, expected_objects = 0;
    std::vector<EffectParam> params;
    std::vector<uint32_t> root_params;
    std::vector<EffectTechnique> techniques;
    std::vector<EffectPass> passes;
    std::vector<std::vector<uint8_t>> objects;
    std::vector<uint32_t> handles, strings;
    // Texture proxy the active pass last bound per sampler register.
    d3d9::BoundTextures bound_textures;
    // ID3DXEffectPool this effect was created with, and its 'shared' params by full name.
    uint32_t pool = 0;
    uint32_t clip = ~0u, previous_clip = ~0u;
};
enum class EffectHandleType : uint8_t { Parameter, Technique, Pass };
// Node addresses survive unordered_map rehash. All access stays under
// g_effect_mu and release_effect_metadata removes handles before their owner.
struct EffectHandleRef {
    uint32_t object, index;
    EffectHandleType type;
    EffectMeta* owner=nullptr;
};
std::unordered_map<uint32_t, EffectMeta> g_effect_meta;
std::unordered_map<uint32_t, EffectHandleRef> g_effect_handles;
// Direct-mapped cache in front of g_effect_handles (guarded by g_effect_mu like the map).
// Map nodes are stable; any erase clears the cache.
struct HandleCacheSlot { uint32_t handle = 0; EffectHandleRef* ref = nullptr; };
HandleCacheSlot g_handle_cache[4096];
EffectHandleRef* find_handle_ref(uint32_t handle) {
    if (!fear2_experiment(FEAR2_EXP_HANDLE_CACHE)) {
        const auto it = g_effect_handles.find(handle);
        return it == g_effect_handles.end() ? nullptr : &it->second;
    }
    HandleCacheSlot& slot = g_handle_cache[((handle >> 2) ^ (handle >> 14)) & 4095u];
    if (slot.ref && slot.handle == handle) return slot.ref;
    const auto it = g_effect_handles.find(handle);
    if (it == g_effect_handles.end()) return nullptr;
    slot = {handle, &it->second};
    return slot.ref;
}
void clear_handle_cache() { for (auto& slot : g_handle_cache) slot = {}; }

// Effect pools: parameters flagged D3DX_PARAMETER_SHARED have one value across every
// effect created with the same pool (FEAR 2 sets the static light volumes, fog, exposure,
// etc. through one effect and expects all material effects to see them).
constexpr uint32_t kParamShared = 1;
// Resolve names once at effect creation. A shared update writes only one
// buffer, even when every material in the level uses the bone palette.
using EffectPool = std::unordered_map<std::string, std::shared_ptr<d3d9::SharedValue>>;
std::unordered_map<uint32_t, EffectPool> g_pool_values;

struct EffectBlobReader {
    uint32_t source = 0, length = 0;
    bool valid = true;
    uint32_t failure_code = 0, failure_offset = 0;

    void fail(uint32_t code, uint32_t offset) {
        if (valid) { failure_code = code; failure_offset = offset; }
        valid = false;
    }

    uint32_t u32(uint32_t offset) {
        if (!valid || offset > length || length - offset < 4) { fail(1, offset); return 0; }
        return rd32(source + offset);
    }
    std::string name(uint32_t offset) {
        const uint64_t at64 = uint64_t(offset) + 8;
        if (at64 > length || length - uint32_t(at64) < 4) { fail(2, offset); return {}; }
        const uint32_t at = uint32_t(at64), n = u32(at);
        if (!valid || n > 4096 || n > length - at - 4) { fail(2, offset); return {}; }
        const char* chars = reinterpret_cast<const char*>(rt::host_ptr(source + at + 4));
        std::string out(chars, chars + n);
        while (!out.empty() && out.back() == '\0') out.pop_back();
        return out;
    }
    std::vector<uint8_t> bytes(uint32_t offset, uint32_t count) {
        if (!valid || offset > length || count > length - offset || count > 0x10000u) { fail(3, offset); return {}; }
        std::vector<uint8_t> out(count);
        if (count) std::memcpy(out.data(), rt::host_ptr(source + offset), count);
        return out;
    }
};

uint32_t parse_effect_type(EffectBlobReader& r, EffectMeta& meta, uint32_t& cursor,
                           uint32_t parent, const std::string& path, uint32_t flags,
                           bool inherited = false, const EffectParam* parent_type = nullptr,
                           const std::string& element_suffix = {}) {
    if (meta.params.size() >= kEffectMaxItems || !r.valid) { r.fail(4, cursor); return 0xFFFFFFFFu; }
    EffectParam p;
    p.parent = parent;
    p.flags = flags;
    if (inherited && parent_type) {
        p.name = parent_type->name;
        p.semantic = parent_type->semantic;
        p.cls = parent_type->cls; p.type = parent_type->type;
        p.rows = parent_type->rows; p.columns = parent_type->columns;
        p.members = parent_type->members;
        p.bytes = parent_type->bytes;
        p.full_name = path + element_suffix;
    } else {
        p.type = r.u32(cursor); cursor += 4;
        p.cls = r.u32(cursor); cursor += 4;
        const uint32_t name_offset = r.u32(cursor); cursor += 4;
        const uint32_t semantic_offset = r.u32(cursor); cursor += 4;
        p.name = r.name(name_offset);
        p.semantic = r.name(semantic_offset);
        p.full_name = path.empty() ? p.name : path + "." + p.name;
        p.elements = r.u32(cursor); cursor += 4;
        switch (p.cls) {
            case 1: // vector: columns precede rows in the binary typedef
                p.columns = r.u32(cursor); cursor += 4;
                p.rows = r.u32(cursor); cursor += 4;
                p.bytes = 4 * p.rows * p.columns;
                break;
            case 0: case 2: case 3:
                p.rows = r.u32(cursor); cursor += 4;
                p.columns = r.u32(cursor); cursor += 4;
                p.bytes = 4 * p.rows * p.columns;
                break;
            case 5:
                p.members = r.u32(cursor); cursor += 4;
                break;
            case 4:
                if (p.type == 10 || (p.type >= 11 && p.type <= 14)) p.bytes = 0;
                else if (p.type == 4 || (p.type >= 5 && p.type <= 9) || p.type == 15 || p.type == 16) p.bytes = 4;
                break;
            default:
                break;
        }
    }
    const uint32_t index = uint32_t(meta.params.size());
    meta.params.push_back(std::move(p));
    const uint32_t element_count = inherited ? 0 : meta.params[index].elements;
    const uint32_t member_count = meta.params[index].members;
    if (element_count) {
        const uint32_t members_cursor = cursor;
        uint64_t total_bytes = 0;
        for (uint32_t i = 0; i < element_count && r.valid; ++i) {
            uint32_t child_cursor = members_cursor;
            const std::string suffix = "[" + std::to_string(i) + "]";
            const uint32_t child = parse_effect_type(r, meta, child_cursor, index,
                meta.params[index].full_name, flags, true, &meta.params[index], suffix);
            if (child == 0xFFFFFFFFu) break;
            meta.params[index].children.push_back(child);
            total_bytes += meta.params[child].bytes;
            if (meta.params[index].cls == 5) cursor = child_cursor;
        }
        if (total_bytes <= 0x10000u) meta.params[index].bytes = uint32_t(total_bytes);
        else r.fail(5, cursor);
    } else if (member_count) {
        uint64_t total_bytes = 0;
        for (uint32_t i = 0; i < member_count && r.valid; ++i) {
            const uint32_t child = parse_effect_type(r, meta, cursor, index,
                meta.params[index].full_name, flags);
            if (child == 0xFFFFFFFFu) break;
            meta.params[index].children.push_back(child);
            total_bytes += meta.params[child].bytes;
        }
        if (total_bytes <= 0x10000u) meta.params[index].bytes = uint32_t(total_bytes);
        else r.fail(5, cursor);
    }
    return index;
}

// Annotations are (typedef offset, value offset) pairs, laid out like
// parameters. They are kept as flagged params so the value getters work on them.
void parse_effect_annotations(EffectBlobReader& r, EffectMeta& meta, uint32_t& cursor, uint32_t count,
                              std::vector<uint32_t>& out) {
    if (count > 4096 || cursor > r.length || count > (r.length - cursor) / 8) { r.fail(11, cursor); return; }
    for (uint32_t i = 0; i < count && r.valid; ++i) {
        const uint32_t type_offset = r.u32(cursor), value_offset = r.u32(cursor + 4);
        cursor += 8;
        uint32_t typedef_cursor = 8 + type_offset;
        const uint32_t first = uint32_t(meta.params.size());
        const uint32_t index = parse_effect_type(r, meta, typedef_cursor, 0xFFFFFFFFu, {}, 0);
        if (index == 0xFFFFFFFFu) return;
        for (uint32_t k = first; k < meta.params.size(); ++k) meta.params[k].annotation = true;
        EffectParam& p = meta.params[index];
        const uint32_t value_at = 8 + value_offset;
        if (p.cls == 4 && p.type == 4) {
            p.string_object = r.u32(value_at);
            p.value.assign(4, 0);
        } else if (p.cls != 4 && p.bytes) {
            p.value = r.bytes(value_at, p.bytes);
        } else if (p.bytes) {
            p.value.assign(p.bytes, 0);
        }
        out.push_back(index);
    }
}

EffectMeta parse_effect_metadata(uint32_t source, uint32_t length) {
    EffectMeta meta;
    meta.source = source;
    meta.source_length = length;
    EffectBlobReader r{source, length};
    if (length < 16) {
        meta.parse_valid = false;
        meta.parse_failure_code = 21;
        meta.parse_failure_offset = length;
        return meta;
    }
    // D3DX effect blobs start with bytes 01 09 FF FE, which rd32 reads as
    // 0xFEFF0901 on the little-endian guest/host representation.
    if (r.u32(0) != 0xFEFF0901u) {
        if (r.valid) r.fail(22, 0);
        meta.parse_valid = false;
        meta.parse_failure_code = r.failure_code;
        meta.parse_failure_offset = r.failure_offset;
        return meta;
    }
    const uint32_t body = 8 + r.u32(4);
    uint32_t cursor = body;
    const uint32_t param_count = r.u32(cursor); cursor += 4;
    const uint32_t technique_count = r.u32(cursor); cursor += 4;
    (void)r.u32(cursor); cursor += 4; // compiled shader count
    const uint32_t object_count = r.u32(cursor); cursor += 4;
    meta.expected_params = param_count;
    meta.expected_techniques = technique_count;
    meta.expected_objects = object_count;
    if (param_count > 1024 || technique_count > 256 || object_count > kEffectMaxItems || cursor > length) {
        r.fail(23, cursor);
        meta.parse_valid = false;
        meta.parse_failure_code = r.failure_code;
        meta.parse_failure_offset = r.failure_offset;
        meta.parse_cursor = cursor;
        return meta;
    }
    meta.objects.resize(object_count);
    for (uint32_t i = 0; i < param_count && r.valid; ++i) {
        const uint32_t type_offset = r.u32(cursor); cursor += 4;
        const uint32_t value_offset = r.u32(cursor); cursor += 4;
        const uint32_t flags = r.u32(cursor); cursor += 4;
        const uint32_t annotations = r.u32(cursor); cursor += 4;
        uint32_t typedef_cursor = 8 + type_offset;
        const uint32_t index = parse_effect_type(r, meta, typedef_cursor, 0xFFFFFFFFu, {}, flags);
        if (index == 0xFFFFFFFFu) break;
        meta.root_params.push_back(index);
        meta.params[index].annotations = annotations;
        const uint32_t value_at = 8 + value_offset;
        if (meta.params[index].cls != 4 && meta.params[index].bytes)
            meta.params[index].value = r.bytes(value_at, meta.params[index].bytes);
        else if (meta.params[index].bytes)
            meta.params[index].value.assign(meta.params[index].bytes, 0);
        if (meta.params[index].cls == 4 && meta.params[index].type == 4 && !meta.params[index].elements)
            meta.params[index].string_object = r.u32(value_at);
        if (meta.params[index].cls == 4 && sampler_type(meta.params[index].type)) {
            const uint32_t sampler_state_count = r.u32(value_at);
            if (sampler_state_count > kEffectMaxItems || value_at > length ||
                sampler_state_count > (length - std::min(value_at + 4, length)) / 16) {
                r.fail(10, value_at);
                break;
            }
            for (uint32_t state_index = 0; state_index < sampler_state_count; ++state_index) {
                const uint32_t state_at = value_at + 4 + state_index * 16;
                EffectState state;
                state.operation = r.u32(state_at);
                state.index = r.u32(state_at + 4);
                const uint32_t state_type_offset = r.u32(state_at + 8);
                const uint32_t state_value_offset = r.u32(state_at + 12);
                state.value = r.u32(8 + state_value_offset);
                if (state.operation == 164) state.object_id = state.value;
                (void)state_type_offset;
                meta.params[index].sampler_states.push_back(std::move(state));
            }
        }
        std::vector<uint32_t> annotation_list;
        parse_effect_annotations(r, meta, cursor, annotations, annotation_list);
        meta.params[index].annotation_list = std::move(annotation_list);
    }
    for (uint32_t t = 0; t < technique_count && r.valid; ++t) {
        EffectTechnique technique;
        const uint32_t name_offset = r.u32(cursor); cursor += 4;
        technique.name = r.name(name_offset);
        technique.annotations = r.u32(cursor); cursor += 4;
        const uint32_t pass_count = r.u32(cursor); cursor += 4;
        if (pass_count > kEffectMaxItems || technique.annotations > 4096) { r.fail(12, cursor); break; }
        if (technique.annotations > (length - std::min(cursor, length)) / 8) { r.fail(13, cursor); break; }
        parse_effect_annotations(r, meta, cursor, technique.annotations, technique.annotation_list);
        const uint32_t technique_index = uint32_t(meta.techniques.size());
        meta.techniques.push_back(std::move(technique));
        for (uint32_t p = 0; p < pass_count && r.valid; ++p) {
            EffectPass pass;
            const uint32_t pass_name_offset = r.u32(cursor); cursor += 4;
            pass.name = r.name(pass_name_offset);
            pass.annotations = r.u32(cursor); cursor += 4;
            const uint32_t state_count = r.u32(cursor); cursor += 4;
            if (state_count > kEffectMaxItems || pass.annotations > 4096) { r.fail(14, cursor); break; }
            if (pass.annotations > (length - std::min(cursor, length)) / 8) { r.fail(15, cursor); break; }
            parse_effect_annotations(r, meta, cursor, pass.annotations, pass.annotation_list);
            if (state_count > (length - std::min(cursor, length)) / 16) { r.fail(16, cursor); break; }
            pass.technique = technique_index;
            pass.states.reserve(state_count);
            for (uint32_t s = 0; s < state_count && r.valid; ++s) {
                EffectState state;
                state.operation = r.u32(cursor);
                state.index = r.u32(cursor + 4);
                const uint32_t type_offset = r.u32(cursor + 8);
                const uint32_t value_offset = r.u32(cursor + 12);
                cursor += 16;
                state.value = r.u32(8 + value_offset);
                if (state.operation == 146 || state.operation == 147) {
                    const uint32_t type = r.u32(8 + type_offset);
                    const uint32_t cls = r.u32(12 + type_offset);
                    if (cls == 4 && (type == 15 || type == 16)) {
                        state.object_id = r.u32(8 + value_offset);
                        if (state.object_id >= object_count) r.fail(17, 8 + value_offset);
                        else if (state.operation == 146) pass.vertex_object = state.object_id;
                        else pass.pixel_object = state.object_id;
                    }
                }
                pass.states.push_back(state);
            }
            const uint32_t pass_index = uint32_t(meta.passes.size());
            meta.passes.push_back(std::move(pass));
            meta.techniques[technique_index].passes.push_back(pass_index);
        }
    }
    if (r.valid && meta.root_params.size() == param_count && meta.techniques.size() == technique_count) {
        const uint32_t string_count = r.u32(cursor);
        const uint32_t resource_count = r.u32(cursor + 4);
        cursor += 8;
        if (string_count > kEffectMaxItems || resource_count > kEffectMaxItems) r.fail(18, cursor - 8);
        for (uint32_t i = 0; i < string_count && r.valid; ++i) {
            const uint32_t object_id = r.u32(cursor);
            const uint32_t size = r.u32(cursor + 4);
            if (object_id >= object_count || size > length || size > length - std::min(cursor + 8, length)) { r.fail(19, cursor); break; }
            meta.objects[object_id] = r.bytes(cursor + 8, size);
            cursor += 8 + ((size + 3) & ~3u);
        }
        for (uint32_t i = 0; i < resource_count && r.valid; ++i) {
            const uint32_t technique = r.u32(cursor);
            const uint32_t pass_index = r.u32(cursor + 4);
            (void)r.u32(cursor + 8); // array element
            const uint32_t state_index = r.u32(cursor + 12);
            const uint32_t usage = r.u32(cursor + 16);
            const uint32_t size = r.u32(cursor + 20);
            if (size > length || size > length - std::min(cursor + 24, length)) { r.fail(20, cursor); break; }
            if (technique != 0xFFFFFFFFu && technique < meta.techniques.size() &&
                pass_index < meta.techniques[technique].passes.size()) {
                const uint32_t pi = meta.techniques[technique].passes[pass_index];
                EffectPass& pass = meta.passes[pi];
                if (state_index < pass.states.size() && usage == 0) {
                    const uint32_t object_id = pass.states[state_index].object_id;
                    if (object_id < meta.objects.size()) {
                        meta.objects[object_id] = r.bytes(cursor + 24, size);
                        if (pass.states[state_index].operation == 146) pass.vertex_offset = cursor + 24;
                        if (pass.states[state_index].operation == 147) pass.pixel_offset = cursor + 24;
                    }
                }
            } else if (technique == 0xFFFFFFFFu && pass_index < meta.root_params.size() && usage == 1) {
                EffectParam& param = meta.params[meta.root_params[pass_index]];
                if (sampler_type(param.type) && state_index < param.sampler_states.size() && size) {
                    const char* text = reinterpret_cast<const char*>(rt::host_ptr(source + cursor + 24));
                    const uint32_t text_length = uint32_t(std::find(text, text + size, '\0') - text);
                    param.sampler_states[state_index].reference_name.assign(text, text_length);
                }
            }
            cursor += 24 + ((size + 3) & ~3u);
        }
    }
    meta.parse_valid = r.valid;
    meta.parse_cursor = cursor;
    meta.parse_failure_code = r.failure_code;
    meta.parse_failure_offset = r.failure_offset;
    meta.parsed = r.valid && meta.root_params.size() == param_count && meta.techniques.size() == technique_count && cursor <= length;
    return meta;
}

uint32_t effect_guest_string(EffectMeta& meta, const std::string& value) {
    const uint32_t p = rt::heap_alloc(uint32_t(value.size() + 1), true);
    if (!p) return 0;
    if (!value.empty()) std::memcpy(rt::host_ptr(p), value.data(), value.size());
    wr8(p + uint32_t(value.size()), 0);
    meta.strings.push_back(p);
    return p;
}

void register_effect_handles(EffectMeta& meta) {
    for (uint32_t i = 0; i < meta.params.size(); ++i) {
        EffectParam& p = meta.params[i];
        // A string's value is a guest char* (what GetString returns).
        if (p.string_object < meta.objects.size()) {
            const std::vector<uint8_t>& text = meta.objects[p.string_object];
            const std::string s(text.begin(), std::find(text.begin(), text.end(), uint8_t(0)));
            const uint32_t ptr = effect_guest_string(meta, s);
            p.value.resize(4);
            std::memcpy(p.value.data(), &ptr, 4);
        }
        p.guest_name = effect_guest_string(meta, p.name);
        if (!p.semantic.empty()) p.guest_semantic = effect_guest_string(meta, p.semantic);
        p.handle = rt::heap_alloc(4, true);
        wr32(p.handle, kEffectHandleMagic);
        meta.handles.push_back(p.handle);
    }
    for (EffectTechnique& t : meta.techniques) {
        t.guest_name = effect_guest_string(meta, t.name);
        t.handle = rt::heap_alloc(4, true);
        wr32(t.handle, kEffectHandleMagic);
        meta.handles.push_back(t.handle);
    }
    for (EffectPass& p : meta.passes) {
        p.guest_name = effect_guest_string(meta, p.name);
        p.handle = rt::heap_alloc(4, true);
        wr32(p.handle, kEffectHandleMagic);
        meta.handles.push_back(p.handle);
    }
}

void release_effect_metadata(uint32_t object) {
    std::vector<uint32_t> handles, strings;
    {
        std::lock_guard lk(g_effect_mu);
        auto it = g_effect_meta.find(object);
        if (it == g_effect_meta.end()) return;
        handles.swap(it->second.handles);
        strings.swap(it->second.strings);
        for (uint32_t h : handles) g_effect_handles.erase(h);
        clear_handle_cache();
        g_effect_meta.erase(it);
    }
    for (uint32_t p : handles) rt::heap_free(p);
    for (uint32_t p : strings) rt::heap_free(p);
}

EffectShaders extract_effect_shaders(uint32_t device_proxy, uint32_t source, uint32_t length) {
    EffectShaders out;
    out.device = static_cast<IDirect3DDevice9*>(d3d9_host(device_proxy));
    if (!out.device || !source || length < 4) return out;
    out.device->AddRef();
    const auto* words = reinterpret_cast<const uint32_t*>(rt::host_ptr(source));
    for (uint32_t offset = 0; offset + 4 <= length;) {
        const uint32_t version = rd32(source + offset);
        const uint32_t type = version >> 16;
        const uint32_t major = (version >> 8) & 0xFF;
        if ((type == 0xFFFE || type == 0xFFFF) && major >= 1 && major <= 3) {
            const uint32_t bytes = d3d9::shader_bytecode_size(words + offset / 4, (length - offset) / 4);
            if (bytes && bytes <= length - offset) {
                bool accepted = false;
                if (type == 0xFFFE && !out.vertex) {
                    if (SUCCEEDED(out.device->CreateVertexShader(words + offset / 4, &out.vertex))) {
                        out.vertex_offset = offset;
                        out.vertex_bytes = bytes;
                        out.vertex_guest = rt::heap_alloc(bytes);
                        if (out.vertex_guest) std::memcpy(rt::host_ptr(out.vertex_guest), rt::host_ptr(source + offset), bytes);
                        accepted = true;
                    }
                } else if (type == 0xFFFF && !out.pixel) {
                    if (SUCCEEDED(out.device->CreatePixelShader(words + offset / 4, &out.pixel))) {
                        out.pixel_offset = offset;
                        out.pixel_bytes = bytes;
                        out.pixel_guest = rt::heap_alloc(bytes);
                        if (out.pixel_guest) std::memcpy(rt::host_ptr(out.pixel_guest), rt::host_ptr(source + offset), bytes);
                        accepted = true;
                    }
                }
                if (accepted) {
                    if (out.vertex && out.pixel) break;
                    offset += bytes;
                    continue;
                }
            }
        }
        offset += 4;
    }
    return out;
}

void destroy_effect_shaders(EffectShaders& shaders) {
    if (shaders.saved) { shaders.saved->Release(); shaders.saved = nullptr; }
    if (shaders.vertex) shaders.vertex->Release();
    if (shaders.pixel) shaders.pixel->Release();
    if (shaders.vertex_guest) rt::heap_free(shaders.vertex_guest);
    if (shaders.pixel_guest) rt::heap_free(shaders.pixel_guest);
    for (EffectPassShaders& pass : shaders.pass_shaders) {
        if (pass.ambient_pixel) pass.ambient_pixel->Release();
        if (pass.vertex) pass.vertex->Release();
        if (pass.pixel) pass.pixel->Release();
        if (pass.vertex_guest) rt::heap_free(pass.vertex_guest);
        if (pass.pixel_guest) rt::heap_free(pass.pixel_guest);
        if (pass.vertex_ctab.ctab) rt::heap_free(pass.vertex_ctab.ctab);
        if (pass.pixel_ctab.ctab) rt::heap_free(pass.pixel_ctab.ctab);
    }
    if (shaders.device) shaders.device->Release();
    shaders = {};
}

EffectShaders extract_effect_pass_shaders(uint32_t device_proxy, const EffectMeta& meta) {
    EffectShaders out;
    out.device = static_cast<IDirect3DDevice9*>(d3d9_host(device_proxy));
    if (!out.device || !meta.parsed || meta.passes.empty()) return {};
    out.device->AddRef();
    out.pass_shaders.resize(meta.passes.size());
    for (uint32_t i = 0; i < meta.passes.size(); ++i) {
        const EffectPass& info = meta.passes[i];
        EffectPassShaders& shaders = out.pass_shaders[i];
        if (info.vertex_object < meta.objects.size()) {
            const auto& code = meta.objects[info.vertex_object];
            if (code.size() >= 4 && (code.size() & 3u) == 0) {
                const auto* words = reinterpret_cast<const uint32_t*>(code.data());
                const uint32_t bytes = d3d9::shader_bytecode_size(words, uint32_t(code.size() / 4));
                if (bytes && bytes <= code.size() && SUCCEEDED(out.device->CreateVertexShader(words, &shaders.vertex))) {
                    shaders.vertex_offset = info.vertex_offset;
                    shaders.vertex_bytes = bytes;
                    shaders.vertex_guest = rt::heap_alloc(bytes);
                    if (shaders.vertex_guest) {
                        std::memcpy(rt::host_ptr(shaders.vertex_guest), code.data(), bytes);
                        shaders.has_vertex_ctab = parse_ctab(shaders.vertex_guest, shaders.vertex_ctab);
                    }
                }
            }
        }
        if (info.pixel_object < meta.objects.size()) {
            const auto& code = meta.objects[info.pixel_object];
            if (code.size() >= 4 && (code.size() & 3u) == 0) {
                const auto* words = reinterpret_cast<const uint32_t*>(code.data());
                const uint32_t bytes = d3d9::shader_bytecode_size(words, uint32_t(code.size() / 4));
                if (bytes && bytes <= code.size() && SUCCEEDED(out.device->CreatePixelShader(words, &shaders.pixel))) {
                    shaders.pixel_offset = info.pixel_offset;
                    shaders.pixel_bytes = bytes;
                    shaders.pixel_guest = rt::heap_alloc(bytes);
                    if (shaders.pixel_guest) {
                        std::memcpy(rt::host_ptr(shaders.pixel_guest), code.data(), bytes);
                        shaders.has_pixel_ctab = parse_ctab(shaders.pixel_guest, shaders.pixel_ctab);
                    }
                }
            }
        }
    }
    // The captured skinned base pass only samples emissive (a black 4x4
    // placeholder on the weapon). Supply the actual diffuse map on s1.
    static const bool ambient = [] {
        const char* value = std::getenv("FEAR2_SKINNED_AMBIENT");
        return !value || std::strcmp(value, "0") != 0;
    }();
    bool found = false;
    for (EffectPassShaders& shaders : out.pass_shaders) {
        found |= shaders.vertex || shaders.pixel;
#if defined(__SWITCH2__)
        static const bool guard_depth = !std::getenv("FEAR2_KEEP_DECAL_BIAS");
        static const bool guard_lights = !std::getenv("FEAR2_KEEP_LIGHT_BIAS");
        static const bool guard_water = !std::getenv("FEAR2_KEEP_WATER_DEPTH");
        if (shaders.vertex_guest && shaders.pixel_guest) {
            const auto* vs = RECOMP_MEM(shaders.vertex_guest);
            const auto* ps = RECOMP_MEM(shaders.pixel_guest);
            if (guard_depth && d3d9::world_decal(vs, shaders.vertex_bytes, ps, shaders.pixel_bytes))
                shaders.depth_pass = d3d9::DepthPass::Decal;
            else if (guard_water && d3d9::pool_surface(vs, shaders.vertex_bytes, ps, shaders.pixel_bytes))
                shaders.depth_pass = d3d9::DepthPass::Water;
            else if (guard_water && d3d9::pool_refraction(vs, shaders.vertex_bytes, ps, shaders.pixel_bytes))
                shaders.depth_pass = d3d9::DepthPass::Refraction;
            else if (guard_lights)
                shaders.depth_pass = d3d9::light_pass(vs, shaders.vertex_bytes, ps, shaders.pixel_bytes);
        }
#endif
        if (!ambient || !shaders.vertex_guest || !shaders.pixel_guest || !shaders.has_pixel_ctab) continue;
        const auto code = d3d9::skinned_ambient(RECOMP_MEM(shaders.vertex_guest), shaders.vertex_bytes,
                                                 RECOMP_MEM(shaders.pixel_guest), shaders.pixel_bytes);
        if (code.empty()) continue;
        const HRESULT hr = out.device->CreatePixelShader(reinterpret_cast<const DWORD*>(code.data()),
                                                         &shaders.ambient_pixel);
        if (FAILED(hr)) {
            rt::log("effect: skinned fill shader unavailable hr=%08X", unsigned(hr));
            continue;
        }
        Constant diffuse{};
        diffuse.name = "sDiffuseMapSampler";
        diffuse.set = RS_SAMPLER;
        diffuse.reg = 1;
        diffuse.count = 1;
        shaders.pixel_ctab.constants.push_back(std::move(diffuse));
    }
    if (!found) destroy_effect_shaders(out);
    // Size upload snapshots once, after adding any extra shader bindings.
    for (auto& pass : out.pass_shaders) {
        for (const auto* table : {&pass.vertex_ctab, &pass.pixel_ctab}) {
            for (const auto& c : table->constants) {
                if (c.set == RS_SAMPLER) ++pass.sampler_count;
                else pass.float_count += size_t(c.count) * 4;
            }
        }
    }
    return out;
}

// Called under g_effect_mu. Cache the binding, never the current value.
void resolve_binding(EffectMeta& meta, Constant& c) {
    if (c.resolved) return;
    c.resolved = true;
    for (uint32_t i = 0; i < meta.params.size(); ++i) {
        EffectParam& p = meta.params[i];
        if (p.annotation || p.name != c.name) continue;
        if (c.set != RS_SAMPLER) {
            if (!p.read_value().empty()) { c.parameter_index = i; return; }
            continue;
        }
        if (!sampler_type(p.type)) continue;
        c.parameter_index = i;
        for (const auto& state : p.sampler_states) {
            if (state.operation != 164 || state.reference_name.empty()) continue;
            for (uint32_t j = 0; j < meta.params.size(); ++j) {
                const auto& texture = meta.params[j];
                if (texture.annotation || texture.name != state.reference_name) continue;
                c.texture_index = j;
                break;
            }
            break;
        }
        return;
    }
}

// Append a snapshot before releasing the effect lock. Bone matrices already
// have the GPU's row stride. Scalars and short vectors need zero padding.
uint32_t append_registers(std::vector<float>& dst, const Constant& c,
                          const std::vector<uint8_t>& bytes, bool floating) {
    const size_t n = bytes.size() / 4;
    if (!n || !c.count) return 0;
    const size_t base = dst.size();
    // Constant-sized transpose for complete float4x4 arrays. GCC can use
    // vector loads/shuffles without dynamic strides or per-element branches.
    // Keep partial matrices and truncated register ranges on the general path.
    if (floating && c.cls==C_MATRIX_COLUMNS && c.rows==4 && c.cols==4 &&
        !(n%16) && !(c.count%4)) {
        const size_t count=std::min<size_t>(n/4,c.count);
        dst.resize(base+count*4);
        for (size_t i=0;i<count;i+=4) {
            uint32_t m[16], t[16];
            std::memcpy(m,bytes.data()+i*16,sizeof m);
            for (unsigned y=0;y<4;++y)
                for (unsigned x=0;x<4;++x) t[4*y+x]=m[4*x+y];
            std::memcpy(dst.data()+base+i*4,t,sizeof t);
        }
        return uint32_t(count);
    }
    if (floating && c.cols == 4 && (c.cls == C_MATRIX_ROWS || c.cls == C_VECTOR) &&
        c.rows && n % (c.rows * 4) == 0) {
        const size_t count = std::min<size_t>(c.count, n / 4);
        dst.resize(base + count * 4);
        std::memcpy(dst.data() + base, bytes.data(), count * 16);
        return uint32_t(count);
    }
    if (floating && c.rows == 1 && c.cols == n && n <= 4 && (c.cls == C_SCALAR || c.cls == C_VECTOR)) {
        dst.resize(base + 4, 0.0f);
        std::memcpy(dst.data() + base, bytes.data(), n * 4);
        return 1;
    }
    const uint32_t per = std::max<uint32_t>(1, c.rows) * std::max<uint32_t>(1, c.cols);
    if (n < per) return 0;
    // Pack directly into the reusable upload buffer. Stop at the shader's
    // register limit even if the shared parameter holds a larger array.
    const bool columns = c.cls == C_MATRIX_COLUMNS;
    const uint32_t stride = columns ? c.cols : (c.cls == C_MATRIX_ROWS ? c.rows : 1);
    const uint32_t width = columns ? c.rows : (c.cls == C_MATRIX_ROWS ? c.cols : per);
    if (!stride) return 0;
    const size_t count = std::min<size_t>(c.count, n / per * stride);
    dst.resize(base + count * 4, 0.f);
    size_t reg = 0;
    for (size_t start = 0; reg < count; start += per) {
        for (unsigned axis = 0; axis < stride && reg < count; ++axis, ++reg) {
            for (unsigned j = 0; j < std::min(width, 4u); ++j) {
                const size_t index = start + (columns ? j * c.cols + axis : axis * c.cols + j);
                const auto* src = bytes.data() + index * 4;
                auto& value = dst[base + reg * 4 + j];
                if (floating) std::memcpy(&value, src, 4);
                else {
                    int32_t raw;
                    std::memcpy(&raw, src, 4);
                    value = float(raw);
                }
            }
        }
    }
    return uint32_t(count);
}

// Write packed rows directly into the preshader input range when possible.
void gather_input(std::vector<float>& inputs, std::vector<float>& scratch,
                  const Constant& c, const std::vector<uint8_t>& bytes, bool floating) {
    const size_t off = size_t(c.reg) * 4;
    if (off >= inputs.size()) return;
    const size_t available=inputs.size()-off;
    if (floating && c.cols==4 && c.rows &&
        (c.cls==C_MATRIX_ROWS || c.cls==C_VECTOR) &&
        !bytes.empty() && bytes.size()%(16u*c.rows)==0) {
        const size_t words=std::min({bytes.size()/4, size_t(c.count)*4, available});
        std::memcpy(inputs.data()+off,bytes.data(),words*4);
        return;
    }
    scratch.clear();
    append_registers(scratch,c,bytes,floating);
    std::copy_n(scratch.begin(),std::min(scratch.size(),available),inputs.begin()+off);
}

bool effect_render_state(uint32_t op, D3DRENDERSTATETYPE& state) {
    switch (op) {
        case 0: state = D3DRS_ZENABLE; return true;
        case 1: state = D3DRS_FILLMODE; return true;
        case 6: state = D3DRS_SRCBLEND; return true;
        case 7: state = D3DRS_DESTBLEND; return true;
        case 8: state = D3DRS_CULLMODE; return true;
        case 9: state = D3DRS_ZFUNC; return true;
        case 13: state = D3DRS_ALPHABLENDENABLE; return true;
        case 22: state = D3DRS_STENCILENABLE; return true;
        case 23: state = D3DRS_STENCILFAIL; return true;
        case 24: state = D3DRS_STENCILZFAIL; return true;
        case 25: state = D3DRS_STENCILPASS; return true;
        case 26: state = D3DRS_STENCILFUNC; return true;
        case 73: state = D3DRS_COLORWRITEENABLE; return true;
        case 88: state = D3DRS_TWOSIDEDSTENCILMODE; return true;
        case 89: state = D3DRS_CCW_STENCILFAIL; return true;
        case 90: state = D3DRS_CCW_STENCILZFAIL; return true;
        case 91: state = D3DRS_CCW_STENCILPASS; return true;
        case 99: state = D3DRS_SEPARATEALPHABLENDENABLE; return true;
        case 100: state = D3DRS_SRCBLENDALPHA; return true;
        case 101: state = D3DRS_DESTBLENDALPHA; return true;
        default: return false;
    }
}

bool effect_sampler_state(uint32_t op, D3DSAMPLERSTATETYPE& state) {
    if (op < 165 || op > 175) return false;
    state = D3DSAMPLERSTATETYPE(D3DSAMP_ADDRESSU + (op - 165));
    return true;
}

// Immutable effect opcodes need decoding only once. Keep duplicate writes
// and their order. The mutable values (constants and textures) stay live.
void prepare_effect_commands(EffectMeta& meta) {
    for (auto& pass:meta.passes) {
        pass.render_commands.clear();
        for (const auto& st:pass.states) {
            D3DRENDERSTATETYPE type;
            if (effect_render_state(st.operation,type))
                pass.render_commands.push_back({uint32_t(type),st.value,st.operation});
        }
    }
    for (auto& p:meta.params) {
        p.sampler_commands.clear();
        for (const auto& st:p.sampler_states) {
            D3DSAMPLERSTATETYPE type;
            if (effect_sampler_state(st.operation,type))
                p.sampler_commands.push_back({uint32_t(type),st.value});
        }
    }
}

// D3DSBT_ALL also restores lights, transforms, geometry streams, viewport
// and fixed-function stages. A single shader pass only owns the state below.
// Cache the layout, never a resource reference, between Begin/End pairs.
struct EffectSnapshot {
    struct Render { D3DRENDERSTATETYPE type; DWORD value = 0; };
    struct Sampler { unsigned slot; D3DSAMPLERSTATETYPE type; DWORD value = 0; };
    struct Texture { unsigned slot; IDirect3DBaseTexture9* value = nullptr; };
    std::vector<Render> render;
    std::vector<Sampler> samplers;
    std::vector<Texture> textures;
    std::vector<float> vs, ps;
    IDirect3DVertexShader9* vertex = nullptr;
    IDirect3DPixelShader9* pixel = nullptr;

    bool prepare(const EffectMeta& m, unsigned index, const EffectPassShaders& pass) {
        for (const auto& st : m.passes[index].states) {
            D3DRENDERSTATETYPE type;
            if (!effect_render_state(st.operation, type)) continue;
            // GFx owns stencil/clip/color masks between batches. Only use
            // compact restore when it cannot roll any of those back.
            if (m.gfx && type != D3DRS_CULLMODE && type != D3DRS_ALPHABLENDENABLE) return false;
            render.push_back({type});
        }
        unsigned nv = pass.vertex_pres ? pass.vertex_pres->output_regs : 0;
        unsigned np = pass.pixel_pres ? pass.pixel_pres->output_regs : 0;
        // Once a pass has run, all CTAB bindings have been resolved. Include
        // even parameters whose current values are empty: CommitChanges may
        // populate them later in the same effect.
        for (auto* table : {&pass.vertex_ctab, &pass.pixel_ctab}) {
            for (const auto& c : table->constants) {
                if (!c.resolved) return false;
                if (c.parameter_index == ~0u) continue;
                if (c.set == RS_FLOAT4) {
                    unsigned& end = table->pixel ? np : nv;
                    end = std::max(end, unsigned(c.reg) + c.count);
                } else if (c.set == RS_SAMPLER) {
                    if (c.texture_index == ~0u) continue;
                    if (c.reg >= 16) return false;
                    textures.push_back({c.reg});
                    for (const auto& st : m.params[c.parameter_index].sampler_states) {
                        D3DSAMPLERSTATETYPE type;
                        if (effect_sampler_state(st.operation, type)) samplers.push_back({c.reg, type});
                    }
                } else return false; // integer/boolean constants need the full path
            }
        }
        if (nv > 256 || np > 224) return false;
        vs.resize(4 * nv);
        ps.resize(4 * np);
        return true;
    }

    void clear_refs() {
        if (vertex) { vertex->Release(); vertex = nullptr; }
        if (pixel) { pixel->Release(); pixel = nullptr; }
        for (auto& t : textures) if (t.value) { t.value->Release(); t.value = nullptr; }
    }
    ~EffectSnapshot() { clear_refs(); }

    // Multi-pass technique: restore the union of what any pass writes.
    // Each pass must qualify on its own; duplicates are dropped.
    bool prepare_passes(const EffectMeta& m, const std::vector<uint32_t>& indices,
                        const std::vector<EffectPassShaders>& shaders) {
        size_t nvs = 0, nps = 0;
        for (uint32_t index : indices) {
            if (index >= shaders.size() || !shaders[index].preshaders_parsed) return false;
            EffectSnapshot part;
            if (!part.prepare(m, index, shaders[index])) return false;
            for (const auto& r : part.render) {
                bool seen = false;
                for (const auto& have : render) seen |= have.type == r.type;
                if (!seen) render.push_back({r.type});
            }
            for (const auto& t : part.textures) {
                bool seen = false;
                for (const auto& have : textures) seen |= have.slot == t.slot;
                if (!seen) textures.push_back({t.slot});
            }
            for (const auto& s : part.samplers) {
                bool seen = false;
                for (const auto& have : samplers) seen |= have.slot == s.slot && have.type == s.type;
                if (!seen) samplers.push_back({s.slot, s.type});
            }
            if (part.vs.size() > nvs) nvs = part.vs.size();
            if (part.ps.size() > nps) nps = part.ps.size();
        }
        vs.resize(nvs);
        ps.resize(nps);
        return true;
    }

    bool capture(IDirect3DDevice9* d) {
        auto fail = [&]() { clear_refs(); return false; };
        if (FAILED(d->GetVertexShader(&vertex)) || FAILED(d->GetPixelShader(&pixel))) return fail();
        for (auto& r : render) if (FAILED(d->GetRenderState(r.type, &r.value))) return fail();
        for (auto& t : textures) if (FAILED(d->GetTexture(t.slot, &t.value))) return fail();
        for (auto& s : samplers) if (FAILED(d->GetSamplerState(s.slot, s.type, &s.value))) return fail();
        if (!vs.empty() && FAILED(d->GetVertexShaderConstantF(0, vs.data(), unsigned(vs.size()/4)))) return fail();
        if (!ps.empty() && FAILED(d->GetPixelShaderConstantF(0, ps.data(), unsigned(ps.size()/4)))) return fail();
        return true;
    }

    HRESULT restore(IDirect3DDevice9* d) {
        HRESULT hr = D3D_OK;
        auto check = [&](HRESULT result) { if (FAILED(result)) hr = result; };
        check(d->SetVertexShader(vertex));
        check(d->SetPixelShader(pixel));
        for (auto& r : render) check(d->SetRenderState(r.type, r.value));
        for (auto& t : textures) check(d->SetTexture(t.slot, t.value));
        for (auto& s : samplers) check(d->SetSamplerState(s.slot, s.type, s.value));
        if (!vs.empty()) check(d->SetVertexShaderConstantF(0, vs.data(), unsigned(vs.size()/4)));
        if (!ps.empty()) check(d->SetPixelShaderConstantF(0, ps.data(), unsigned(ps.size()/4)));
        clear_refs();
        return hr;
    }
};

// why (optional) names the reason a compact snapshot could not be used.
bool capture_effect_state(EffectShaders& shaders, const EffectMeta& m, const char** why = nullptr) {
#if defined(__SWITCH2__)
    auto fail = [&](const char* reason) { if (why) *why = reason; return false; };
    static const bool full = std::getenv("FEAR2_FULL_STATEBLOCK") != nullptr;
    const auto& passes = m.techniques[m.current_technique].passes;
    static const bool full_ui = std::getenv("FEAR2_FULL_UI_STATE") != nullptr;
    if (full || (m.gfx && full_ui)) return fail("forced");
    if (passes.size() > 1) {
        const uint32_t t = m.current_technique;
        if (shaders.multi.size() <= t) { shaders.multi.resize(t + 1); shaders.multi_checked.resize(t + 1, 0); }
        if (!shaders.multi_checked[t]) {
            // Later passes are parsed at their first BeginPass; retry until all are.
            for (uint32_t index : passes)
                if (index >= shaders.pass_shaders.size() || !shaders.pass_shaders[index].preshaders_parsed)
                    return fail("preshaders-unparsed");
            auto candidate = std::make_shared<EffectSnapshot>();
            if (candidate->prepare_passes(m, passes, shaders.pass_shaders)) shaders.multi[t] = std::move(candidate);
            shaders.multi_checked[t] = 1;
        }
        auto& snap = shaders.multi[t];
        if (!snap) return fail("multi-pass");
        if (snap.use_count() != 1) return fail("nested-begin");
        if (!snap->capture(shaders.device)) return fail("capture-failed");
        shaders.restoring = snap;
        ++d3d9::render_ticks.compact;
        return true;
    }
    if (passes.empty()) return fail("multi-pass");
    if (passes[0] >= shaders.pass_shaders.size()) return fail("no-pass-shaders");
    auto& p = shaders.pass_shaders[passes[0]];
    if (!p.preshaders_parsed) return fail("preshaders-unparsed");
    if (!p.snapshot_checked) {
        auto candidate = std::make_shared<EffectSnapshot>();
        if (candidate->prepare(m, passes[0], p)) p.snapshot = std::move(candidate);
        p.snapshot_checked = true;
    }
    if (!p.snapshot) return fail("snapshot-unsupported");
    if (p.snapshot.use_count() != 1) return fail("nested-begin");
    if (!p.snapshot->capture(shaders.device)) return fail("capture-failed");
    shaders.restoring = p.snapshot;
    ++d3d9::render_ticks.compact;
    return true;
#else
    return false;
#endif
}

// f_006150C0 writes both biases between batches. None of the states in
// effect_render_state owns them. A full block can otherwise undo an engine
// reset at End, or remove the bias from a newly selected first-person model.
HRESULT apply_effect_block(IDirect3DDevice9* dev, IDirect3DStateBlock9* block) {
#if defined(__SWITCH2__)
    DWORD bias, slope;
    if (dev && d3d9::guard_scene_bias() &&
        !FAILED(dev->GetRenderState(D3DRS_DEPTHBIAS, &bias)) &&
        !FAILED(dev->GetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, &slope))) {
        fear2_geom_bump();
        const HRESULT hr = block->Apply();
        if (FAILED(hr)) return hr;
        DWORD restored;
        if (FAILED(dev->GetRenderState(D3DRS_DEPTHBIAS, &restored)) || restored != bias) {
            const HRESULT result = dev->SetRenderState(D3DRS_DEPTHBIAS, bias);
            if (FAILED(result)) return result;
            static std::atomic<bool> reported{false};
            if (!reported.exchange(true)) rt::log("effect: preserved engine depth bias across full restore");
        }
        if (FAILED(dev->GetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, &restored)) || restored != slope)
            return dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, slope);
        return hr;
    }
#endif
    fear2_geom_bump();
    return block->Apply();
}

// Keep capacity across draw calls without consuming libnx thread-local storage.
// The device calls below run outside g_effect_mu. A nested or concurrent bind
// gets private storage until the outermost call has finished its uploads.
struct ConstantUpload { bool pixel; uint32_t set, reg, count; size_t offset; };
// Compile the immutable CTAB layout once per pass. Never cache a pointer
// into an effect pool or the value itself. All uploads still run on each bind.
struct RegisterPlan {
    struct Field {
        uint32_t param, words, offset, count;
        uint16_t rows,cols;
        enum Kind { Direct, Short, Columns } kind;
    };
    std::vector<Field> fields;
    std::vector<ConstantUpload> ranges;
    std::vector<uint32_t> samplers[2];
    size_t words=0;

    bool compile(EffectMeta& meta,Table& table,unsigned stage) {
        for (size_t i=0;i<table.constants.size();++i) {
            auto& c=table.constants[i];
            resolve_binding(meta,c);
            if (c.parameter_index==~0u || !c.count) {
                if (c.set==RS_SAMPLER && c.parameter_index!=~0u) samplers[stage].push_back(i);
                continue;
            }
            if (c.set==RS_SAMPLER) { samplers[stage].push_back(i); continue; }
            if (c.set!=RS_FLOAT4 || !c.rows || !c.cols || c.cols>4 || c.rows>4) return false;
            size_t n=meta.params[c.parameter_index].read_value().size()/4;
            if (!n || n>65536) return false;
            Field f{c.parameter_index,uint32_t(n),uint32_t(words),0,c.rows,c.cols,Field::Direct};
            if (c.cols==4 && (c.cls==C_MATRIX_ROWS || c.cls==C_VECTOR) && n%(c.rows*4)==0) {
                f.count=std::min<size_t>(c.count,n/4);
            } else if (c.cls==C_MATRIX_COLUMNS && n%(c.rows*c.cols)==0) {
                f.count=std::min<size_t>(c.count,n/c.rows);
                f.kind=Field::Columns;
            } else if ((c.cls==C_MATRIX_ROWS || (c.rows==1 && (c.cls==C_SCALAR || c.cls==C_VECTOR))) &&
                       n%(c.rows*c.cols)==0) {
                f.count=std::min<size_t>(c.count,n/c.cols);
                f.kind=Field::Short;
            } else return false;
            if (!f.count || words+4*f.count>4*(256+224)) return false;
            fields.push_back(f);
            if (!ranges.empty() && ranges.back().pixel==table.pixel &&
                ranges.back().reg+ranges.back().count==c.reg) ranges.back().count+=f.count;
            else ranges.push_back({table.pixel,RS_FLOAT4,c.reg,f.count,words});
            words+=4*f.count;
        }
        return true;
    }
    bool pack(const EffectMeta& meta,std::vector<float>& dst) const {
        dst.resize(words);
        for (auto& f:fields) {
            const auto& bytes=meta.params[f.param].read_value();
            if (bytes.size()/4!=f.words) { dst.clear(); return false; }
            float* out=dst.data()+f.offset;
            const auto* src=bytes.data();
            if (f.kind==Field::Direct) {
                std::memcpy(out,src,16*f.count);
            } else if (f.kind==Field::Short) {
                for (unsigned i=0;i<f.count;++i) {
                    std::memset(out+4*i,0,16);
                    std::memcpy(out+4*i,src+4*i*f.cols,4*f.cols);
                }
            } else if (f.rows==4 && f.cols==4 && !(f.count%4)) {
                for (unsigned i=0;i<f.count;i+=4) {
                    uint32_t m[16],t[16];
                    std::memcpy(m,src+16*i,sizeof m);
                    for (unsigned y=0;y<4;++y)
                        for (unsigned x=0;x<4;++x) t[4*y+x]=m[4*x+y];
                    std::memcpy(out+4*i,t,sizeof t);
                }
            } else {
                for (unsigned i=0;i<f.count;++i) {
                    const unsigned origin=(i/f.cols)*f.rows*f.cols + i%f.cols;
                    std::memset(out+4*i,0,16);
                    for (unsigned j=0;j<f.rows;++j)
                        std::memcpy(out+4*i+j,src+4*(origin+j*f.cols),4);
                }
            }
        }
        return true;
    }
};

struct SamplerUpload { uint32_t index, texture; size_t first, end; };
struct PresJob { std::shared_ptr<Preshader> pres; bool pixel = false; std::vector<float> inputs; };
// Cached within the exclusive workspace lease. Never skip device uploads:
// another effect can overwrite the same register between draws.
struct PresResult {
    std::weak_ptr<Preshader> owner;
    const Preshader* key = nullptr;
    std::vector<float> inputs, out;
    std::vector<bool> written;
    bool matches(const PresJob& job) const {
        return key == job.pres.get() && !owner.expired() &&
               inputs.size() == job.inputs.size() &&
               (inputs.empty() || std::memcmp(inputs.data(), job.inputs.data(), inputs.size()*sizeof(float)) == 0);
    }
    void remember(const PresJob& job) {
        owner = job.pres;
        key = job.pres.get();
        inputs = job.inputs;
    }
};
struct EffectWorkspace {
    PresResult results[64];
    std::vector<RenderCommand> states;
    std::vector<SamplerCommand> commands;
    std::vector<float> registers, scratch, temps;
    std::vector<int> integers;
    std::vector<BOOL> booleans;
    std::vector<ConstantUpload> constants;
    std::vector<SamplerUpload> samplers;
    PresJob jobs[2]; // vertex, pixel
};
struct EffectLease {
    static inline EffectWorkspace shared;
    static inline std::atomic_flag busy = ATOMIC_FLAG_INIT;
    EffectWorkspace* work;
    EffectLease() : work(busy.test_and_set(std::memory_order_acquire) ? new EffectWorkspace : &shared) {}
    EffectLease(const EffectLease&) = delete;
    EffectLease& operator=(const EffectLease&) = delete;
    ~EffectLease() {
        if (work != &shared) { delete work; return; }
        work->states.clear();
        work->commands.clear();
        work->registers.clear();
        work->constants.clear();
        work->samplers.clear();
        for (auto& job : work->jobs) job.pres.reset();
        busy.clear(std::memory_order_release);
    }
};

// BeginPass applies the whole pass. CommitChanges (commit) only pushes what
// changed, as D3DX does: constants, and samplers whose texture parameter
// changed. Re-binding unchanged null texture parameters there would undo
// textures the game bound directly on the device for the coming draw.
uint32_t bind_effect_shaders(uint32_t object, bool commit, uint32_t pass_index=0) {
    IDirect3DDevice9* device = nullptr;
    IDirect3DVertexShader9* vertex = nullptr;
    IDirect3DPixelShader9* pixel = nullptr;
    EffectLease lease;
    auto& workspace = *lease.work;
    auto& states = workspace.states;
    auto& registers = workspace.registers;
    auto& samplers = workspace.samplers;
    auto& constants = workspace.constants;
    bool select_ambient = false;
    const bool trace = shim::gpu_dump_active();
    std::string trace_line;
    {
        std::lock_guard lk(g_effect_mu);
        auto meta = g_effect_meta.find(object);
        if (!commit) {
            if (meta == g_effect_meta.end() || !meta->second.parsed ||
                meta->second.current_technique >= meta->second.techniques.size()) return D3DERR_INVALIDCALL;
            const auto& passes = meta->second.techniques[meta->second.current_technique].passes;
            if (pass_index >= passes.size()) return D3DERR_INVALIDCALL;
            meta->second.active_pass=passes[pass_index];
        }
        auto shaders = g_effects.find(object);
        if (shaders == g_effects.end()) return D3D_OK;
        device = shaders->second.device;
        vertex = shaders->second.vertex;
        pixel = shaders->second.pixel;
        if (meta != g_effect_meta.end() && meta->second.active_pass < shaders->second.pass_shaders.size()) {
            EffectPassShaders& pass = shaders->second.pass_shaders[meta->second.active_pass];
            vertex = pass.vertex;
            pixel = pass.pixel;
            // The same pass can draw both sights. Re-evaluate on CommitChanges.
            if (!commit || pass.depth_pass == d3d9::DepthPass::Sight) {
                auto kind = pass.depth_pass;
                if (kind == d3d9::DepthPass::Sight) {
                    const auto& m = meta->second;
                    if (m.clip >= m.params.size()) kind = d3d9::DepthPass::None;
                    else {
                        const auto& clip = m.params[m.clip].read_value();
                        if (!d3d9::remote_sight(clip.data(), clip.size())) kind = d3d9::DepthPass::None;
                    }
                }
                d3d9::active_depth = {kind == d3d9::DepthPass::None ? nullptr : pixel, kind};
            }
            samplers.reserve(pass.sampler_count);
            constants.reserve(pass.vertex_ctab.constants.size() + pass.pixel_ctab.constants.size());
            registers.reserve(std::min<size_t>(pass.float_count, 4 * (256 + 224)));
            if (!commit) states = meta->second.passes[meta->second.active_pass].render_commands;
            auto& bound=meta->second.bound_textures;
            if (!commit) bound.clear();
            bool ambientTexture=false;
            const RegisterPlan* plan=nullptr;
#if defined(__SWITCH2__)
            if (fear2_perf_mode() && !trace) {
                if (!pass.layout_checked) {
                    auto candidate=std::make_shared<RegisterPlan>();
                    if ((!pass.has_vertex_ctab || candidate->compile(meta->second,pass.vertex_ctab,0)) &&
                        (!pass.has_pixel_ctab || candidate->compile(meta->second,pass.pixel_ctab,1)))
                        pass.layout=std::move(candidate);
                    pass.layout_checked=true;
                }
                if (pass.layout && pass.layout->pack(meta->second,registers)) {
                    plan=pass.layout.get();
                    constants=plan->ranges;
                    ++d3d9::render_ticks.planned;
                } else ++d3d9::render_ticks.generic;
            }
#endif
            const auto collect = [&](Table& table,unsigned stage) {
                const size_t entries=plan ? plan->samplers[stage].size() : table.constants.size();
                for (size_t i=0;i<entries;++i) {
                    Constant& c=table.constants[plan ? plan->samplers[stage][i] : i];
                    resolve_binding(meta->second, c);
                    if (c.parameter_index == ~0u) continue;
                    const auto& param = meta->second.params[c.parameter_index];
                    if (c.set == RS_SAMPLER) {
                        if (c.texture_index == ~0u) continue;
                        const auto& texture = meta->second.params[c.texture_index];
                        const auto& bytes = texture.read_value();
                        if (bytes.size() < 4) continue;
                        uint32_t proxy;
                        std::memcpy(&proxy, bytes.data(), 4);
                        // Ambient selection still needs the unchanged s1 value.
                        if (pass.ambient_pixel && c.reg==1 && proxy && !ambientTexture)
                            ambientTexture=d3d9_host(proxy)!=nullptr;
                        // Avoid shared_ptr increments and a second compaction
                        // pass for unchanged samplers on CommitChanges.
                        if (!bound.unchanged(c.reg,proxy) || !commit) {
                            auto& commands=workspace.commands;
                            const auto first=commands.size();
                            const auto& ops=param.sampler_commands;
                            commands.insert(commands.end(),ops.begin(),ops.end());
                            samplers.push_back({c.reg,proxy,first,commands.size()});
                        }
                        if (trace) {
                            char v[16];
                            std::snprintf(v, sizeof v, "=%08X", proxy);
                            trace_line += " s" + std::to_string(c.reg) + ":" + c.name + "->" + texture.name + v;
                        }
                        continue;
                    }
                    const size_t offset = registers.size();
                    const uint32_t count = append_registers(registers, c, param.read_value(), c.set == RS_FLOAT4);
                    if (!count) continue;
                    if (!constants.empty()) {
                        auto& prev = constants.back();
                        if (prev.pixel == table.pixel && prev.set == RS_FLOAT4 && c.set == RS_FLOAT4 &&
                            prev.reg + prev.count == c.reg) {
                            prev.count += count;
                            continue;
                        }
                    }
                    constants.push_back({table.pixel, c.set, c.reg, count, offset});
                }
            };
            if (pass.has_vertex_ctab) collect(pass.vertex_ctab,0);
            if (pass.has_pixel_ctab) collect(pass.pixel_ctab,1);
#if defined(__SWITCH2__)
            if (commit) {
                // Size the potential of skipping unchanged constant uploads:
                // how often a commit packs exactly what this pass packed last
                // time (upper bound; other effects may have run in between).
                static std::atomic<unsigned> commits{0}, identical{0};
                static std::atomic<uint64_t> floats{0};
                const bool same = pass.last_commit.size() == registers.size() &&
                    (registers.empty() || std::memcmp(pass.last_commit.data(), registers.data(),
                                                      registers.size() * sizeof(float)) == 0);
                if (!same) pass.last_commit.assign(registers.begin(), registers.end());
                identical.fetch_add(same ? 1u : 0u, std::memory_order_relaxed);
                floats.fetch_add(registers.size(), std::memory_order_relaxed);
                const unsigned n = commits.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n % 20000 == 0)
                    rt::log("effect: commit stats %u commits, identical-to-previous=%u (%.1f%%), avg-floats=%.1f",
                            n, identical.load(), 100.0 * identical.load() / n, double(floats.load()) / n);
            }
#endif
            if (pass.ambient_pixel) {
                select_ambient = true;
                if (ambientTexture) {
                    pixel=pass.ambient_pixel;
                    static std::atomic<bool> reported{false};
                    if (!reported.load(std::memory_order_relaxed) && !reported.exchange(true))
                        rt::log("effect: skinned diffuse fill active");
                }
            }
            // Preshaders: parse once per pass, gather their parameter inputs now.
            EffectPassShaders& mpass = shaders->second.pass_shaders[meta->second.active_pass];
            if (!mpass.preshaders_parsed) {
                mpass.vertex_pres = parse_preshader(mpass.vertex_guest);
                mpass.pixel_pres = parse_preshader(mpass.pixel_guest);
                mpass.preshaders_parsed = true;
                static std::atomic<int> reports{0};
                if ((mpass.vertex_pres || mpass.pixel_pres) && reports++ < 12)
                    rt::log("preshader: effect %08X pass %u vs %zu ins (%zu inputs) ps %zu ins (%zu inputs)", object,
                            meta->second.active_pass, mpass.vertex_pres ? mpass.vertex_pres->code.size() : size_t(0),
                            mpass.vertex_pres ? mpass.vertex_pres->inputs.size() : size_t(0),
                            mpass.pixel_pres ? mpass.pixel_pres->code.size() : size_t(0),
                            mpass.pixel_pres ? mpass.pixel_pres->inputs.size() : size_t(0));
            }
            const auto gather = [&](const std::shared_ptr<Preshader>& pres, bool pixel) {
                if (!pres) return;
                auto& job = workspace.jobs[pixel ? 1 : 0];
                job.pres = pres;
                job.pixel = pixel;
                job.inputs.assign(size_t(pres->input_regs) * 4 + 4, 0.0f);
                auto& scratch = workspace.scratch;
                for (Constant& c : pres->inputs) {
                    resolve_binding(meta->second, c);
                    if (c.parameter_index == ~0u) continue;
                    const auto& param = meta->second.params[c.parameter_index];
                    gather_input(job.inputs,scratch,c,param.read_value(),param.type==3);
                }
            };
            gather(mpass.vertex_pres, false);
            gather(mpass.pixel_pres, true);
            if (trace) {
                char head[96];
                std::snprintf(head, sizeof head, "effect %08X %s pass %u vctab%d pctab%d samplers:", object,
                              commit ? "commit" : "beginpass", meta->second.active_pass, int(pass.has_vertex_ctab),
                              int(pass.has_pixel_ctab));
                trace_line = head + trace_line;
            }
        }
    }
    if (trace) shim::gpu_dump_note(trace_line.empty() ? "effect " + std::to_string(object) + " bind (no active pass)" : trace_line);
    if (!device) return D3D_OK;
    if (!commit) device->SetVertexShader(vertex);
    if (!commit || select_ambient) device->SetPixelShader(pixel);

    // D3DX effect opcodes differ from the D3DRS enum values. In particular,
    // shadow volume passes use op 73 = 0 to update stencil without drawing
    // the extruded mesh into the scene. The debug passes use 73 = 15.
    for (const auto& state : states) {
        const auto render_state=D3DRENDERSTATETYPE(state.type);
        const HRESULT hr = device->SetRenderState(render_state, state.value);
        if (FAILED(hr)) {
            static std::atomic<unsigned> errors{0};
            if (errors++ < 8) rt::log("effect: render state op=%u value=%u failed hr=%08X",
                                      state.operation, state.value, uint32_t(hr));
        } else if (render_state == D3DRS_COLORWRITEENABLE && state.value == 0) {
            static std::atomic<unsigned> reports{0};
            if (reports++ < 4) rt::log("effect: shadow volume %08X color writes disabled", object);
        }
    }

    for (const SamplerUpload& sampler : samplers) {
        auto* texture = static_cast<IDirect3DBaseTexture9*>(d3d9_host(sampler.texture));
        const HRESULT texture_hr = device->SetTexture(sampler.index, texture);
        if (!texture || FAILED(texture_hr)) {
            static std::atomic<unsigned> reports{0};
            if (++reports <= 10) rt::log("effect: sampler=%u texture=%08X hr=%08X",sampler.index,sampler.texture,uint32_t(texture_hr));
        }
        for (size_t i=sampler.first;i<sampler.end;++i) {
            const auto& state=workspace.commands[i];
            device->SetSamplerState(sampler.index,D3DSAMPLERSTATETYPE(state.type),state.value);
        }
    }

    for (const auto& upload : constants) {
        const float* regs = registers.data() + upload.offset;
        const uint32_t count = upload.count;
        switch (upload.set) {
            case RS_FLOAT4:
                if (upload.pixel) device->SetPixelShaderConstantF(upload.reg, regs, count);
                else device->SetVertexShaderConstantF(upload.reg, regs, count);
                break;
            case RS_INT4: {
                auto& values = workspace.integers;
                values.resize(count * 4);
                for (size_t i = 0; i < values.size(); ++i) values[i] = int(regs[i]);
                if (upload.pixel) device->SetPixelShaderConstantI(upload.reg, values.data(), count);
                else device->SetVertexShaderConstantI(upload.reg, values.data(), count);
                break;
            }
            case RS_BOOL: {
                auto& values = workspace.booleans;
                values.resize(count);
                for (uint32_t i = 0; i < count; ++i) values[i] = regs[i * 4] != 0.0f;
                if (upload.pixel) device->SetPixelShaderConstantB(upload.reg, values.data(), count);
                else device->SetVertexShaderConstantB(upload.reg, values.data(), count);
                break;
            }
            default: break;
        }
    }

    // Preshader outputs: the float constants the shader's own CTAB leaves out.
    for (const PresJob& job : workspace.jobs) {
        if (!job.pres) continue;
        const uintptr_t id = reinterpret_cast<uintptr_t>(job.pres.get());
        auto& result = workspace.results[((id >> 4) ^ (id >> 10)) & 63];
        auto& out = result.out;
        auto& written = result.written;
        if (!result.matches(job)) {
            run_preshader(*job.pres, job.inputs, out, written, workspace.temps);
            result.remember(job);
        }
        for (uint32_t r = 0; r < written.size();) {
            if (!written[r]) { ++r; continue; }
            uint32_t e = r;
            while (e < written.size() && written[e]) ++e;
            if (job.pixel) device->SetPixelShaderConstantF(r, out.data() + size_t(r) * 4, e - r);
            else device->SetVertexShaderConstantF(r, out.data() + size_t(r) * 4, e - r);
            if (trace) {
                char line[160];
                std::snprintf(line, sizeof line, "effect %08X preshader %s c%u..c%u first %g %g %g %g", object,
                              job.pixel ? "ps" : "vs", r, e - 1, out[size_t(r) * 4], out[size_t(r) * 4 + 1],
                              out[size_t(r) * 4 + 2], out[size_t(r) * 4 + 3]);
                shim::gpu_dump_note(line);
            }
            r = e;
        }
    }
    return D3D_OK;
}

void release_effect_shaders(uint32_t object) {
    EffectShaders shaders;
    {
        std::lock_guard lk(g_effect_mu);
        auto it = g_effects.find(object);
        if (it == g_effects.end()) return;
        shaders = it->second;
        g_effects.erase(it);
    }
    destroy_effect_shaders(shaders);
}


void zero_guest(uint32_t ptr, uint32_t bytes) {
    if (!ptr) return;
    const uint32_t n = std::min(bytes, 0x10000u);
    for (uint32_t i = 0; i < n; ++i) wr8(ptr + i, 0);
}

void log_effect_method_once(uint32_t slot) {
    if (slot < 79 && !g_effect_method_logged[slot].load(std::memory_order_relaxed) &&
        !g_effect_method_logged[slot].exchange(true, std::memory_order_relaxed))
        rt::log("D3DX effect method slot %u", slot);
}

uint32_t effect_creator_string() {
    std::lock_guard lk(g_effect_mu);
    static uint32_t creator = 0;
    if (!creator) {
        constexpr char text[] = "D3DX Effect Compiler";
        creator = rt::heap_alloc(sizeof(text), true);
        if (creator) std::memcpy(rt::host_ptr(creator), text, sizeof(text));
    }
    return creator;
}

bool find_effect_handle_locked(uint32_t object, uint32_t handle, EffectHandleType type, uint32_t* index) {
    EffectHandleRef* const it = find_handle_ref(handle);
    if (!it || it->object != object || it->type != type) return false;
    if (index) *index = it->index;
    return true;
}

bool copy_effect_param_value(uint32_t object, uint32_t handle, std::vector<uint8_t>& value) {
    std::lock_guard lk(g_effect_mu);
    EffectHandleRef* const ref = find_handle_ref(handle);
    if (!ref || ref->object != object || ref->type != EffectHandleType::Parameter) return false;
    const auto effect = g_effect_meta.find(object);
    if (effect == g_effect_meta.end() || !effect->second.parsed || ref->index >= effect->second.params.size()) return false;
    value = effect->second.params[ref->index].read_value();
    return true;
}

bool set_effect_param_value(uint32_t object, uint32_t handle, const uint8_t* data, uint32_t bytes) {
    std::lock_guard lk(g_effect_mu);
    EffectHandleRef* const ref = find_handle_ref(handle);
    if (!ref || ref->object != object || ref->type != EffectHandleType::Parameter) return false;
    auto* effect = ref->owner;
    if (!effect || !effect->parsed || ref->index >= effect->params.size()) return false;
    EffectParam& param = effect->params[ref->index];
    if (bytes > 0x10000u || (bytes && !data)) return false;
    auto& bytes_out = param.edit_value();
    if (bytes_out.size() < bytes) bytes_out.resize(bytes);
    if (bytes) std::memcpy(bytes_out.data(), data, bytes);
    // Motion blur stopgap: the previous-frame clip matrix the engine supplies is
    // wildly different from the current one for static objects (~174 degrees of
    // rotation between two frames), which saturates the velocity buffer and
    // smears the whole screen. Feed the current matrix as "previous" (zero
    // velocity) unless FEAR2_MOTION_BLUR=1.
#if defined(__SWITCH2__)
    const bool keep_blur = visual::motion_blur.load(std::memory_order_relaxed);
#else
    static const bool keep_blur = std::getenv("FEAR2_MOTION_BLUR") != nullptr;
#endif
    if (!keep_blur && bytes == 64) {
        auto& m = *effect;
        if (m.clip != ~0u && m.previous_clip != ~0u &&
            (ref->index == m.clip || ref->index == m.previous_clip)) {
            const auto& current = m.params[m.clip].read_value();
            auto& previous = m.params[m.previous_clip].edit_value();
            if (previous.size() < 64) previous.resize(64);
            if (current.size() >= 64) std::memcpy(previous.data(), current.data(), 64);
        }
    }
    static const bool trace_camera = std::getenv("FEAR2_TRACE_CAMERA") != nullptr;
    if (trace_camera && bytes == 64 && param.name == "k_mObjectToClip") {
        // Camera trace: the clip matrix's w row is the view direction (+ position term).
        static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(1);
        const auto now = std::chrono::steady_clock::now();
        // Only world geometry (identity object-to-world), so the row is the camera's.
        bool world = false;
        if (now - last > std::chrono::milliseconds(250)) {
            for (const EffectParam& q : effect->params) {
                if (q.annotation || q.name != "k_mObjectToWorld" || q.read_value().size() < 48) continue;
                float w[12];
                std::memcpy(w, q.read_value().data(), 48);
                static const float id[12] = {1,0,0,0, 0,1,0,0, 0,0,1,0};
                world = true;
                for (int k = 0; k < 12; ++k) if (std::fabs(w[k] - id[k]) > 1e-4f) world = false;
                break;
            }
        }
        if (world) {
            last = now;
            float m[16];
            std::memcpy(m, data, 64);
            rt::log("cam: fwd %.3f %.3f %.3f w %.1f | x-row %.3f %.3f %.3f", m[12], m[13], m[14], m[15], m[0], m[1], m[2]);
        }
    }
    return true;
}

bool set_effect_param_matrices(uint32_t object, uint32_t handle, const float* data,
                               uint32_t count, bool transpose) {
    if (!data || !count) return false;
    std::lock_guard lk(g_effect_mu);
    EffectHandleRef* const ref = find_handle_ref(handle);
    if (!ref || ref->object != object || ref->type != EffectHandleType::Parameter) return false;
    auto* effect = ref->owner;
    if (!effect || !effect->parsed || ref->index >= effect->params.size()) return false;
    EffectParam& param = effect->params[ref->index];
    if ((param.cls != C_MATRIX_ROWS && param.cls != C_MATRIX_COLUMNS) || !param.rows || !param.columns) return false;
    count = std::min<uint32_t>(count, param.elements ? param.elements : 1u);
    Constant shape{};
    shape.cls = uint16_t(param.cls); shape.rows = uint16_t(param.rows); shape.cols = uint16_t(param.columns);
    const std::vector<float> packed = matrices(shape, data, count, transpose);
    const uint32_t bytes = uint32_t(packed.size() * sizeof(float));
    if (bytes > param.read_value().size()) return false;
    if (bytes) std::memcpy(param.edit_value().data(), packed.data(), bytes);
    return true;
}

uint32_t lookup_effect_parameter(uint32_t object, uint32_t parent_handle, const char* key, bool by_semantic) {
    if (!key) return 0;
    std::lock_guard lk(g_effect_mu);
    auto effect = g_effect_meta.find(object);
    if (effect == g_effect_meta.end() || !effect->second.parsed) return 0;
    uint32_t parent = 0xFFFFFFFFu;
    if (parent_handle) {
        if (!find_effect_handle_locked(object, parent_handle, EffectHandleType::Parameter, &parent)) return 0;
    }
    const std::string wanted(key);
    for (uint32_t i = 0; i < effect->second.params.size(); ++i) {
        const EffectParam& p = effect->second.params[i];
        if (p.annotation) continue;
        if (parent != 0xFFFFFFFFu) {
            const std::string& prefix = effect->second.params[parent].full_name;
            if (p.full_name.size() <= prefix.size() || p.full_name.compare(0, prefix.size(), prefix) != 0 ||
                (p.full_name[prefix.size()] != '.' && p.full_name[prefix.size()] != '[')) continue;
        }
        if (by_semantic ? p.semantic == wanted : (p.full_name == wanted || p.name == wanted)) return p.handle;
    }
    return 0;
}

uint32_t effect_method_result(uint32_t slot, const Args& a) {
#if defined(__SWITCH2__)
    d3d9::RenderTimer timer{(slot == 63 || slot == 67) ? d3d9::render_ticks.state : d3d9::render_ticks.bindings};
#endif
    const uint32_t self = a[0];
    log_effect_method_once(slot);
    switch (slot) {
        case 0: return com_qi_self(nullptr, a);
        case 1: return com_addref(nullptr, a);
        case 2:
            if (rd32(self + 4) == 1) { release_effect_shaders(self); release_effect_metadata(self); }
            return com_release(nullptr, a);
        case 3:
            if (!a[1]) return D3DERR_INVALIDCALL;
            zero_guest(a[1], 16);
            if (const uint32_t creator = effect_creator_string()) wr32(a[1], creator);
            {
                std::lock_guard lk(g_effect_mu);
                const auto it = g_effect_meta.find(self);
                if (it == g_effect_meta.end() || !it->second.parsed) return E_FAIL;
                wr32(a[1] + 4, uint32_t(it->second.root_params.size()));
                wr32(a[1] + 8, uint32_t(it->second.techniques.size()));
            }
            return D3D_OK;
        case 4: { // GetParameterDesc
            if (!a[2]) return D3DERR_INVALIDCALL;
            uint32_t index;
            std::lock_guard lk(g_effect_mu);
            const auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed || !find_effect_handle_locked(self, a[1], EffectHandleType::Parameter, &index) || index >= it->second.params.size()) return D3DERR_INVALIDCALL;
            const EffectParam& p = it->second.params[index];
            zero_guest(a[2], 44);
            wr32(a[2] + 0, p.guest_name); wr32(a[2] + 4, p.guest_semantic);
            wr32(a[2] + 8, p.cls); wr32(a[2] + 12, p.type);
            wr32(a[2] + 16, p.rows); wr32(a[2] + 20, p.columns);
            wr32(a[2] + 24, p.elements); wr32(a[2] + 28, p.annotations);
            wr32(a[2] + 32, p.members); wr32(a[2] + 36, p.flags);
            wr32(a[2] + 40, p.bytes);
            return D3D_OK;
        }
        case 5: { // GetTechniqueDesc
            if (!a[2]) return D3DERR_INVALIDCALL;
            uint32_t index;
            std::lock_guard lk(g_effect_mu);
            const auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed || !find_effect_handle_locked(self, a[1], EffectHandleType::Technique, &index) || index >= it->second.techniques.size()) return D3DERR_INVALIDCALL;
            const EffectTechnique& t = it->second.techniques[index];
            wr32(a[2], t.guest_name); wr32(a[2] + 4, uint32_t(t.passes.size())); wr32(a[2] + 8, t.annotations);
            return D3D_OK;
        }
        case 6: { // GetPassDesc
            if (!a[2]) return D3DERR_INVALIDCALL;
            uint32_t index;
            std::lock_guard lk(g_effect_mu);
            const auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed || !find_effect_handle_locked(self, a[1], EffectHandleType::Pass, &index) || index >= it->second.passes.size()) return D3DERR_INVALIDCALL;
            const EffectPass& p = it->second.passes[index];
            wr32(a[2], p.guest_name); wr32(a[2] + 4, p.annotations);
            auto shaders = g_effects.find(self);
            if (shaders != g_effects.end() && index < shaders->second.pass_shaders.size()) {
                wr32(a[2] + 8, shaders->second.pass_shaders[index].vertex_guest);
                wr32(a[2] + 12, shaders->second.pass_shaders[index].pixel_guest);
            } else {
                wr32(a[2] + 8, shaders == g_effects.end() ? 0 : shaders->second.vertex_guest);
                wr32(a[2] + 12, shaders == g_effects.end() ? 0 : shaders->second.pixel_guest);
            }
            return D3D_OK;
        }
        case 7:
            zero_guest(a[2], 8);
            return D3D_OK;
        case 8: case 11: { // GetParameter / GetParameterElement
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed) return 0;
            std::vector<uint32_t>* children = &it->second.root_params;
            if (a[1]) {
                uint32_t parent;
                if (!find_effect_handle_locked(self, a[1], EffectHandleType::Parameter, &parent) || parent >= it->second.params.size()) return 0;
                children = &it->second.params[parent].children;
            }
            if (a[2] >= children->size()) return 0;
            return it->second.params[(*children)[a[2]]].handle;
        }
        case 9: case 10:
            return lookup_effect_parameter(self, a[1], a.str(2), slot == 10);
        case 12: { // GetTechnique
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            return it != g_effect_meta.end() && it->second.parsed && a[1] < it->second.techniques.size() ? it->second.techniques[a[1]].handle : 0;
        }
        case 13: { // GetTechniqueByName
            const std::string wanted = a.str(1) ? a.str(1) : "";
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed) return 0;
            for (const auto& t : it->second.techniques) if (t.name == wanted) return t.handle;
            return 0;
        }
        case 14: { // GetPass
            uint32_t technique;
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed || !find_effect_handle_locked(self, a[1], EffectHandleType::Technique, &technique) || technique >= it->second.techniques.size()) return 0;
            const auto& passes = it->second.techniques[technique].passes;
            return a[2] < passes.size() ? it->second.passes[passes[a[2]]].handle : 0;
        }
        case 15: { // GetPassByName
            const std::string wanted = a.str(2) ? a.str(2) : "";
            uint32_t technique;
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed || !find_effect_handle_locked(self, a[1], EffectHandleType::Technique, &technique) || technique >= it->second.techniques.size()) return 0;
            for (uint32_t pass : it->second.techniques[technique].passes) if (it->second.passes[pass].name == wanted) return it->second.passes[pass].handle;
            return 0;
        }
        case 16: case 17:
            return 0;
        case 18: case 19: { // GetAnnotation(object, index) / GetAnnotationByName(object, name)
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed) return 0;
            EffectMeta& m = it->second;
            const std::vector<uint32_t>* list = nullptr;
            uint32_t index;
            if (find_effect_handle_locked(self, a[1], EffectHandleType::Parameter, &index) && index < m.params.size())
                list = &m.params[index].annotation_list;
            else if (find_effect_handle_locked(self, a[1], EffectHandleType::Technique, &index) && index < m.techniques.size())
                list = &m.techniques[index].annotation_list;
            else if (find_effect_handle_locked(self, a[1], EffectHandleType::Pass, &index) && index < m.passes.size())
                list = &m.passes[index].annotation_list;
            if (!list) return 0;
            if (slot == 18) return a[2] < list->size() ? m.params[(*list)[a[2]]].handle : 0;
            const char* wanted = a.str(2);
            if (!wanted) return 0;
            for (uint32_t annotation : *list)
                if (m.params[annotation].name == wanted) return m.params[annotation].handle;
            return 0;
        }
        case 20: { // SetValue
            const uint32_t n = std::min(a[3], 0x10000u);
            const bool ok = set_effect_param_value(self, a[1], n ? reinterpret_cast<const uint8_t*>(rt::host_ptr(a[2])) : nullptr, n);
            if (shim::gpu_dump_active()) {
                std::string name = "?";
                {
                    std::lock_guard lk(g_effect_mu);
                    EffectHandleRef* const ref = find_handle_ref(a[1]);
                    const auto effect = ref ? g_effect_meta.find(ref->object) : g_effect_meta.end();
                    if (effect != g_effect_meta.end() && ref->index < effect->second.params.size())
                        name = effect->second.params[ref->index].name;
                }
                char line[192];
                std::snprintf(line, sizeof line, "effect %08X setvalue %s handle %08X bytes %u first %08X ok %d", self, name.c_str(),
                              a[1], n, n >= 4 && a[2] ? rd32(a[2]) : 0u, int(ok));
                std::string full = line;
                if (a[2] && n >= 48 && n <= 64 && name.find("Clip") != std::string::npos) {
                    full += " m";
                    for (uint32_t k = 0; k < n / 4; ++k) {
                        const uint32_t bits = rd32(a[2] + 4 * k);
                        float f; std::memcpy(&f, &bits, 4);
                        char v[24]; std::snprintf(v, sizeof v, " %.5g", f);
                        full += v;
                    }
                }
                shim::gpu_dump_note(full);
            }
            return ok ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 21: { // GetValue
            if (!a[2]) return D3DERR_INVALIDCALL;
            std::vector<uint8_t> value;
            if (!copy_effect_param_value(self, a[1], value)) return D3DERR_INVALIDCALL;
            const uint32_t n = std::min<uint32_t>(a[3], uint32_t(value.size()));
            if (n) std::memcpy(rt::host_ptr(a[2]), value.data(), n);
            return D3D_OK;
        }
        case 22: case 26: case 30: { // scalar setters
            uint32_t v = a[2];
            return set_effect_param_value(self, a[1], reinterpret_cast<const uint8_t*>(&v), 4) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 23: case 27: case 31: { // scalar getters
            if (!a[2]) return D3DERR_INVALIDCALL;
            std::vector<uint8_t> value;
            if (!copy_effect_param_value(self, a[1], value) || value.size() < 4) return D3DERR_INVALIDCALL;
            std::memcpy(rt::host_ptr(a[2]), value.data(), 4);
            return D3D_OK;
        }
        case 24: case 28: case 32: case 36: { // scalar/vector array setters
            const uint32_t unit = slot == 36 ? 16u : 4u;
            const uint32_t n = std::min(a[3], 0x10000u / unit) * unit;
            return set_effect_param_value(self, a[1], n ? reinterpret_cast<const uint8_t*>(rt::host_ptr(a[2])) : nullptr, n) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 25: case 29: case 33: case 37: case 41: case 47: { // array / matrix getters
            if (!a[2]) return D3DERR_INVALIDCALL;
            std::vector<uint8_t> value;
            if (!copy_effect_param_value(self, a[1], value)) return D3DERR_INVALIDCALL;
            const uint32_t unit = (slot == 37 ? 16u : (slot == 41 || slot == 47 ? 64u : 4u));
            const uint32_t n = std::min<uint32_t>(a[3], uint32_t(value.size()) / unit) * unit;
            if (n) std::memcpy(rt::host_ptr(a[2]), value.data(), n);
            return D3D_OK;
        }
        case 34: { // SetVector
            return set_effect_param_value(self, a[1], reinterpret_cast<const uint8_t*>(rt::host_ptr(a[2])), 16) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 38: case 44: { // SetMatrix / SetMatrixTranspose
            const auto* data = reinterpret_cast<const float*>(rt::host_ptr(a[2]));
            return set_effect_param_matrices(self, a[1], data, 1, slot == 44) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 40: case 46: { // SetMatrixArray / SetMatrixTransposeArray
            const auto* data = reinterpret_cast<const float*>(rt::host_ptr(a[2]));
            return set_effect_param_matrices(self, a[1], data, std::min(a[3], 1024u), slot == 46) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 42: case 48: { // SetMatrixPointerArray / SetMatrixTransposePointerArray
            const uint32_t count = std::min(a[3], 1024u);
            std::vector<float> data(size_t(count) * 16);
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t matrix = rd32(a[2] + i * 4);
                if (!matrix) return D3DERR_INVALIDCALL;
                std::memcpy(data.data() + size_t(i) * 16, rt::host_ptr(matrix), 64);
            }
            return set_effect_param_matrices(self, a[1], data.data(), count, slot == 48) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 35: case 39: case 43: case 45: case 49: { // vector / matrix getters
            if (!a[2]) return D3DERR_INVALIDCALL;
            std::vector<uint8_t> value;
            const uint32_t n = (slot == 35 ? 16u : 64u);
            if (!copy_effect_param_value(self, a[1], value) || value.size() < n) return D3DERR_INVALIDCALL;
            std::memcpy(rt::host_ptr(a[2]), value.data(), n);
            return D3D_OK;
        }
        case 50: { // SetString
            const uint32_t v = a[2];
            return set_effect_param_value(self, a[1], reinterpret_cast<const uint8_t*>(&v), 4) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 51: { // GetString
            if (!a[2]) return D3DERR_INVALIDCALL;
            std::vector<uint8_t> value;
            if (!copy_effect_param_value(self, a[1], value) || value.size() < 4) return D3DERR_INVALIDCALL;
            const uint32_t string_ptr = uint32_t(value[0]) | (uint32_t(value[1]) << 8) | (uint32_t(value[2]) << 16) | (uint32_t(value[3]) << 24);
            wr32(a[2], string_ptr);
            return D3D_OK;
        }
        case 52: { // SetTexture
            const uint32_t texture = a[2];
            return set_effect_param_value(self, a[1], reinterpret_cast<const uint8_t*>(&texture), 4) ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 53: { // GetTexture
            if (!a[2]) return D3DERR_INVALIDCALL;
            std::vector<uint8_t> value;
            if (!copy_effect_param_value(self, a[1], value) || value.size() < 4) return D3DERR_INVALIDCALL;
            wr32(a[2], uint32_t(value[0]) | (uint32_t(value[1]) << 8) | (uint32_t(value[2]) << 16) | (uint32_t(value[3]) << 24));
            return D3D_OK;
        }
        case 54: case 55:
            if (a[2]) wr32(a[2], 0);
            return D3D_OK;
        case 56: return D3D_OK;
        case 57: if (a[1]) wr32(a[1], 0); return D3D_OK;
        case 58: { // SetTechnique
            uint32_t index;
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed || !find_effect_handle_locked(self, a[1], EffectHandleType::Technique, &index) || index >= it->second.techniques.size()) return D3DERR_INVALIDCALL;
            it->second.current_technique = index;
            wr32(self + 12, a[1]);
            return D3D_OK;
        }
        case 59: {
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            return it != g_effect_meta.end() && it->second.current_technique < it->second.techniques.size() ? it->second.techniques[it->second.current_technique].handle : 0;
        }
        case 60: { // ValidateTechnique
            uint32_t index;
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed) return D3DERR_INVALIDCALL;
            if (!a[1]) return it->second.current_technique < it->second.techniques.size() ? D3D_OK : D3DERR_INVALIDCALL;
            return find_effect_handle_locked(self, a[1], EffectHandleType::Technique, &index) && index < it->second.techniques.size() ? D3D_OK : D3DERR_INVALIDCALL;
        }
        case 61: { // FindNextValidTechnique
            if (!a[2]) return D3DERR_INVALIDCALL;
            std::lock_guard lk(g_effect_mu);
            auto it = g_effect_meta.find(self);
            if (it == g_effect_meta.end() || !it->second.parsed) { wr32(a[2], 0); return E_FAIL; }
            uint32_t start = 0;
            if (a[1] && !find_effect_handle_locked(self, a[1], EffectHandleType::Technique, &start)) { wr32(a[2], 0); return E_FAIL; }
            const uint32_t next = a[1] ? start + 1 : 0;
            if (next >= it->second.techniques.size()) { wr32(a[2], 0); return E_FAIL; }
            wr32(a[2], it->second.techniques[next].handle);
            return D3D_OK;
        }
        case 62: return 1;
        case 63: // Begin
            if (!a[1]) return D3DERR_INVALIDCALL;
            {
                std::lock_guard lk(g_effect_mu);
                auto it = g_effect_meta.find(self);
                if (it == g_effect_meta.end() || !it->second.parsed || it->second.current_technique >= it->second.techniques.size()) return D3DERR_INVALIDCALL;
                wr32(a[1], uint32_t(it->second.techniques[it->second.current_technique].passes.size()));
                // D3DXFX_DONOTSAVESTATE is bit 0. Capture only when the
                // caller expects automatic restoration at End.
                auto sh = g_effects.find(self);
                const char* why = "unknown";
                if (sh != g_effects.end() && sh->second.device && a[2] == 0 && !sh->second.saved &&
                    !sh->second.restoring && !capture_effect_state(sh->second, it->second, &why)) {
#if defined(__SWITCH2__)
                    ++d3d9::render_ticks.full;
                    // Every effect's first Begin precedes its first BeginPass, so
                    // "preshaders-unparsed" is expected once; report every other
                    // reason the first time per effect and keep running totals.
                    static constexpr const char* reasons[] = {"forced","multi-pass","no-pass-shaders",
                        "preshaders-unparsed","snapshot-unsupported","nested-begin","capture-failed","unknown"};
                    unsigned reason = 7;
                    for (unsigned r = 0; r < 7; ++r) if (std::strcmp(why, reasons[r]) == 0) reason = r;
                    static unsigned totals[8] = {};
                    static unsigned all = 0;
                    ++totals[reason];
                    static std::unordered_set<uint64_t> reported_full;
                    if (reason != 3 && reported_full.size() < 192 &&
                        reported_full.insert((uint64_t(self) << 3) | reason).second) {
                        const auto& tech = it->second.techniques[it->second.current_technique];
                        rt::log("effect: full restore fallback effect=%08X source=%08X len=%u technique=%u passes=%u gfx=%d reason=%s",
                                self, it->second.source, it->second.source_length, it->second.current_technique,
                                unsigned(tech.passes.size()), int(it->second.gfx), why);
                    }
                    if (++all % 2000 == 0)
                        rt::log("effect: full restore totals %u: forced=%u multi-pass=%u no-pass-shaders=%u preshaders-unparsed=%u "
                                "snapshot-unsupported=%u nested-begin=%u capture-failed=%u unknown=%u",
                                all, totals[0], totals[1], totals[2], totals[3], totals[4], totals[5], totals[6], totals[7]);
#endif
                    const HRESULT hr = sh->second.device->CreateStateBlock(D3DSBT_ALL, &sh->second.saved);
                    static unsigned reports = 0;
                    if (reports++ < 3) rt::log("effect: state capture hr=%08X", uint32_t(hr));
                }
            }
            return D3D_OK;
        case 64: return bind_effect_shaders(self,false,a[1]);
        case 65: return bind_effect_shaders(self,true);
        case 66: case 67: {
            IDirect3DStateBlock9* saved = nullptr;
            std::shared_ptr<EffectSnapshot> snapshot;
            IDirect3DDevice9* snapshot_device = nullptr;
            IDirect3DDevice9* glyph_device = nullptr;
            IDirect3DDevice9* gfx_device = nullptr;
            {
                std::lock_guard lk(g_effect_mu);
                auto meta = g_effect_meta.find(self);
                d3d9::active_depth = {};
                if (meta != g_effect_meta.end()) meta->second.active_pass = 0xFFFFFFFFu;
                auto sh = g_effects.find(self);
                if (slot == 66 && meta != g_effect_meta.end() && meta->second.glyph_pass &&
                    sh != g_effects.end() && pause_text_budget.load()) {
                    // Sample early and later batches, before End restores state.
                    const unsigned left = pause_text_budget.fetch_sub(1);
                    if ((left & (left - 1)) == 0) glyph_device = sh->second.device;
                }
                if (slot == 67 && sh != g_effects.end()) {
                    snapshot = std::move(sh->second.restoring);
                    snapshot_device = sh->second.device;
                    saved = sh->second.saved;
                    sh->second.saved = nullptr;
                    if (meta != g_effect_meta.end() && meta->second.gfx) gfx_device = sh->second.device;
                }
            }
            if (snapshot) return uint32_t(snapshot->restore(snapshot_device));
            if (glyph_device) {
                IDirect3DBaseTexture9* tex = nullptr;
                D3DSURFACE_DESC desc{};
                glyph_device->GetTexture(0, &tex);
                if (tex && tex->GetType() == D3DRTYPE_TEXTURE)
                    static_cast<IDirect3DTexture9*>(tex)->GetLevelDesc(0, &desc);
                auto rs = [&](D3DRENDERSTATETYPE state) {
                    DWORD v = 0;
                    glyph_device->GetRenderState(state, &v);
                    return unsigned(v);
                };
                rt::log("effect: pause glyph atlas=%ux%u fmt=%u color=%X z=%u stencil=%u blend=%u/%u alpha-test=%u",
                        desc.Width, desc.Height, unsigned(desc.Format), rs(D3DRS_COLORWRITEENABLE),
                        rs(D3DRS_ZENABLE), rs(D3DRS_STENCILENABLE), rs(D3DRS_SRCBLEND),
                        rs(D3DRS_DESTBLEND), rs(D3DRS_ALPHATESTENABLE));
                if (tex) tex->Release();
            }
            if (saved) {
                // GFx sets its own clip masks between batches. Its effects only
                // own alpha blend enable and sometimes cull mode. Applying an
                // ALL block can otherwise resurrect a stencil-only write mask.
                static constexpr D3DRENDERSTATETYPE clip[] = {
                    D3DRS_COLORWRITEENABLE, D3DRS_STENCILENABLE, D3DRS_STENCILFUNC, D3DRS_STENCILREF,
                    D3DRS_STENCILMASK, D3DRS_STENCILWRITEMASK, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL,
                    D3DRS_STENCILPASS, D3DRS_TWOSIDEDSTENCILMODE, D3DRS_SCISSORTESTENABLE};
                DWORD values[std::size(clip)]{};
                RECT scissor{};
                if (gfx_device) {
                    for (size_t i = 0; i < std::size(clip); ++i)
                        gfx_device->GetRenderState(clip[i], &values[i]);
                    gfx_device->GetScissorRect(&scissor);
                }
                const HRESULT hr = apply_effect_block(snapshot_device, saved);
                saved->Release();
                if (FAILED(hr)) return uint32_t(hr);
                if (gfx_device) {
                    for (size_t i = 0; i < std::size(clip); ++i)
                        gfx_device->SetRenderState(clip[i], values[i]);
                    gfx_device->SetScissorRect(&scissor);
                }
            }
            return D3D_OK;
        }
        case 68:
            if (a[1]) wr32(a[1], rd32(self + 8));
            return D3D_OK;
        case 72:
            if (a[1]) wr32(a[1], 0);
            return D3D_OK;
        case 74: return kEffectParameter;
        case 77:
            if (a[2]) {
                wr32(a[2], self);
                com_addref(nullptr, a);
            }
            return D3D_OK;
        default:
            return D3D_OK;
    }
}

template <uint32_t Slot, int N>
void effect_method(X86* c) {
    const Args a{c};
    // The game submits SetValue for nearly every effect parameter.
    // Leave dump formatting and the large cold method switch out of its frame.
    if constexpr (Slot==20) {
        if (!shim::gpu_dump_active()) {
#if defined(__SWITCH2__)
            d3d9::RenderTimer timer{d3d9::render_ticks.bindings};
#endif
            log_effect_method_once(Slot);
            const auto n=std::min(a[3],0x10000u);
            const auto* src=n ? reinterpret_cast<const uint8_t*>(rt::host_ptr(a[2])) : nullptr;
            c->eax=set_effect_param_value(a[0],a[1],src,n) ? D3D_OK : D3DERR_INVALIDCALL;
        } else c->eax=effect_method_result(Slot,a);
    } else if constexpr (Slot==64 || Slot==65) {
#if defined(__SWITCH2__)
        d3d9::RenderTimer timer{d3d9::render_ticks.bindings};
#endif
        log_effect_method_once(Slot);
        c->eax=bind_effect_shaders(a[0],Slot==65,Slot==64 ? a[1] : 0u);
    } else c->eax=effect_method_result(Slot,a);
    c->esp += 4 + 4 * (N + 1);
}

uint32_t effect_vtable() {
    static const recomp_fn methods[] = {
        &effect_method<0,2>, &effect_method<1,0>, &effect_method<2,0>,
        &effect_method<3,1>, &effect_method<4,2>, &effect_method<5,2>, &effect_method<6,2>, &effect_method<7,2>,
        &effect_method<8,2>, &effect_method<9,2>, &effect_method<10,2>, &effect_method<11,2>,
        &effect_method<12,1>, &effect_method<13,1>, &effect_method<14,2>, &effect_method<15,2>,
        &effect_method<16,1>, &effect_method<17,1>, &effect_method<18,2>, &effect_method<19,2>,
        &effect_method<20,3>, &effect_method<21,3>, &effect_method<22,2>, &effect_method<23,2>,
        &effect_method<24,3>, &effect_method<25,3>, &effect_method<26,2>, &effect_method<27,2>,
        &effect_method<28,3>, &effect_method<29,3>, &effect_method<30,2>, &effect_method<31,2>,
        &effect_method<32,3>, &effect_method<33,3>, &effect_method<34,2>, &effect_method<35,2>,
        &effect_method<36,3>, &effect_method<37,3>, &effect_method<38,2>, &effect_method<39,2>,
        &effect_method<40,3>, &effect_method<41,3>, &effect_method<42,3>, &effect_method<43,3>,
        &effect_method<44,2>, &effect_method<45,2>, &effect_method<46,3>, &effect_method<47,3>,
        &effect_method<48,3>, &effect_method<49,3>, &effect_method<50,2>, &effect_method<51,2>,
        &effect_method<52,2>, &effect_method<53,2>, &effect_method<54,2>, &effect_method<55,2>,
        &effect_method<56,3>,
        &effect_method<57,1>, &effect_method<58,1>, &effect_method<59,0>, &effect_method<60,1>,
        &effect_method<61,2>, &effect_method<62,2>, &effect_method<63,2>, &effect_method<64,1>,
        &effect_method<65,0>, &effect_method<66,0>, &effect_method<67,0>, &effect_method<68,1>,
        &effect_method<69,0>, &effect_method<70,0>, &effect_method<71,1>, &effect_method<72,1>,
        &effect_method<73,0>, &effect_method<74,0>, &effect_method<75,1>, &effect_method<76,1>,
        &effect_method<77,2>, &effect_method<78,4>
    };
    static const uint32_t table = []() {
        const uint32_t vt = rt::heap_alloc(uint32_t(sizeof(methods)));
        for (uint32_t i = 0; i < uint32_t(sizeof(methods) / sizeof(methods[0])); ++i)
            wr32(vt + 4 * i, rt::alloc_thunk(methods[i]));
        return vt;
    }();
    return table;
}
uint32_t effect_pool_vtable() {
    static uint32_t vt=make_vtable({&COM_FN<2,com_qi_self>, &COM_FN<0,com_addref>, &COM_FN<0,com_release>});
    return vt;
}

// Block-compressed formats (4x4 blocks). Returns bytes per block or 0.
uint32_t dxt_block_bytes(uint32_t fmt) {
    switch (fmt) {
        case 0x31545844u: return 8;                                                  // DXT1
        case 0x32545844u: case 0x33545844u: case 0x34545844u: case 0x35545844u: return 16; // DXT2-5
        default: return 0;
    }
}
thread_local const char* g_load_fail = "";
#define LOAD_FAIL(why) do { g_load_fail = (why); return D3DERR_INVALIDCALL; } while (0)

// Honor subrect offsets and padding. Adjacent rows/slices can share a copy.
static void copy_texture_rows(uint8_t* out,uint64_t dstRow,uint64_t dstSlice,
                              const uint8_t* src,uint64_t srcRow,uint64_t srcSlice,
                              size_t bytes,unsigned rows,unsigned depth) {
    if (dstRow==bytes && srcRow==bytes) {
        bytes*=rows;
        rows=1;
        if (dstSlice==bytes && srcSlice==bytes) {
            bytes*=depth;
            depth=1;
        }
    }
    for (unsigned z=0;z<depth;++z)
        for (unsigned y=0;y<rows;++y)
            std::memcpy(out+z*dstSlice+y*dstRow,src+z*srcSlice+y*srcRow,bytes);
}

uint32_t load_surface_from_memory(const Args& a) {
    g_load_fail = "";
    auto* dst=static_cast<IDirect3DSurface9*>(d3d9_host(a[0]));
    if (!dst || !a[3]) LOAD_FAIL("null dst/src");
    D3DSURFACE_DESC desc{};
    if (FAILED(dst->GetDesc(&desc))) LOAD_FAIL("GetDesc");
    RectI dr=guest_rect(a[2], RectI{0,0,int32_t(desc.Width),int32_t(desc.Height)});
    if (dr.left<0 || dr.top<0 || dr.right>int32_t(desc.Width) || dr.bottom>int32_t(desc.Height) || dr.right<=dr.left || dr.bottom<=dr.top) LOAD_FAIL("dst rect");
    RectI sr=guest_rect(a[7], RectI{0,0,dr.right-dr.left,dr.bottom-dr.top});
    if (sr.left<0 || sr.top<0 || sr.right<=sr.left || sr.bottom<=sr.top) LOAD_FAIL("src rect");
    if (const uint32_t bb = dxt_block_bytes(a[4])) {
        // Compressed upload: only same-format, unscaled, block-aligned copies (all FEAR 2 does).
        if (a[4] != uint32_t(desc.Format)) LOAD_FAIL("dxt format conversion");
        if (sr.right-sr.left != dr.right-dr.left || sr.bottom-sr.top != dr.bottom-dr.top) LOAD_FAIL("dxt scale");
        if ((dr.left | dr.top | sr.left | sr.top) & 3) LOAD_FAIL("dxt unaligned");
        const uint32_t bx = (uint32_t(dr.right-dr.left)+3)/4, by = (uint32_t(dr.bottom-dr.top)+3)/4;
        const uint32_t pitch = a[5];
        if (!pitch || uint64_t(bx)*bb > pitch) LOAD_FAIL("dxt pitch");
        D3DLOCKED_RECT lock{};
        if (FAILED(dst->LockRect(&lock,nullptr,0))) LOAD_FAIL("dxt lock");
        const uint8_t* src = static_cast<const uint8_t*>(rt::host_ptr(a[3]));
        uint8_t* out = static_cast<uint8_t*>(lock.pBits);
        copy_texture_rows(out+uint64_t(dr.top/4)*uint32_t(lock.Pitch)+uint64_t(dr.left/4)*bb,
                          uint32_t(lock.Pitch),0,src+uint64_t(sr.top/4)*pitch+uint64_t(sr.left/4)*bb,
                          pitch,0,size_t(bx)*bb,by,1);
        dst->UnlockRect();
        return D3D_OK;
    }
    const uint32_t sb=pixel_bytes(a[4]), db=pixel_bytes(uint32_t(desc.Format)), pitch=a[5];
    if (!sb || !db || !pitch || uint64_t(sr.right)*sb>pitch) return D3DERR_INVALIDCALL;
    D3DLOCKED_RECT lock{};
    if (FAILED(dst->LockRect(&lock,nullptr,0))) return D3DERR_INVALIDCALL;
    const uint8_t* src=static_cast<const uint8_t*>(rt::host_ptr(a[3]));
    uint8_t* out=static_cast<uint8_t*>(lock.pBits);
    const uint32_t sw=uint32_t(sr.right-sr.left), sh=uint32_t(sr.bottom-sr.top);
    const uint32_t dw=uint32_t(dr.right-dr.left), dh=uint32_t(dr.bottom-dr.top);
    const uint32_t key=a[9];
    if (!key && sw==dw && sh==dh && a[4]==uint32_t(desc.Format) && lock.Pitch>0) {
        copy_texture_rows(out+uint64_t(dr.top)*lock.Pitch+uint64_t(dr.left)*db,lock.Pitch,0,
                          src+uint64_t(sr.top)*pitch+uint64_t(sr.left)*sb,pitch,0,
                          size_t(dw)*db,dh,1);
        dst->UnlockRect();
        return D3D_OK;
    }
    for(uint32_t y=0;y<dh;++y) for(uint32_t x=0;x<dw;++x) {
        const uint32_t sx=uint32_t(sr.left)+uint32_t(uint64_t(x)*sw/dw), sy=uint32_t(sr.top)+uint32_t(uint64_t(y)*sh/dh);
        const uint8_t* sp=src+uint64_t(sy)*pitch+uint64_t(sx)*sb;
        uint8_t* dp=out+uint64_t(uint32_t(dr.top)+y)*uint32_t(lock.Pitch)+uint64_t(uint32_t(dr.left)+x)*db;
        if (a[4]==uint32_t(desc.Format) && sb==db && key==0) std::memcpy(dp,sp,db);
        else {
            Pixel c{}; if(!decode_pixel(a[4],sp,c)) { dst->UnlockRect(); return D3DERR_INVALIDCALL; }
            if(key && c.r==uint8_t(key>>16) && c.g==uint8_t(key>>8) && c.b==uint8_t(key)) continue;
            if(!encode_pixel(uint32_t(desc.Format),dp,c)) { dst->UnlockRect(); return D3DERR_INVALIDCALL; }
        }
    }
    dst->UnlockRect();
    return D3D_OK;
}

uint32_t load_volume_from_memory(const Args& a) {
    g_load_fail = "";
    auto* dst=static_cast<IDirect3DVolume9*>(d3d9_host(a[0]));
    if(!dst || !a[3]) LOAD_FAIL("null dst/src");
    D3DVOLUME_DESC desc{};
    if(FAILED(dst->GetDesc(&desc))) LOAD_FAIL("GetDesc");
    BoxI db=guest_box(a[2],BoxI{0,0,0,int32_t(desc.Width),int32_t(desc.Height),int32_t(desc.Depth)});
    if(db.left<0||db.top<0||db.front<0||db.right>int32_t(desc.Width)||db.bottom>int32_t(desc.Height)||db.back>int32_t(desc.Depth)||db.right<=db.left||db.bottom<=db.top||db.back<=db.front) LOAD_FAIL("dst box");
    BoxI sb=guest_box(a[8],BoxI{0,0,0,db.right-db.left,db.bottom-db.top,db.back-db.front});
    if(sb.left<0||sb.top<0||sb.front<0||sb.right<=sb.left||sb.bottom<=sb.top||sb.back<=sb.front) LOAD_FAIL("src box");
    const uint32_t rowpitch=a[5], slicepitch=a[6];
    if (const uint32_t bb = dxt_block_bytes(a[4])) {
        if (a[4] != uint32_t(desc.Format)) LOAD_FAIL("dxt format conversion");
        if (sb.right-sb.left != db.right-db.left || sb.bottom-sb.top != db.bottom-db.top || sb.back-sb.front != db.back-db.front) LOAD_FAIL("dxt scale");
        if ((db.left | db.top | sb.left | sb.top) & 3) LOAD_FAIL("dxt unaligned");
        const uint32_t bx = (uint32_t(db.right-db.left)+3)/4, by = (uint32_t(db.bottom-db.top)+3)/4, d = uint32_t(db.back-db.front);
        if (!rowpitch || !slicepitch || uint64_t(bx)*bb > rowpitch) LOAD_FAIL("dxt pitch");
        D3DLOCKED_BOX lock{};
        if (FAILED(dst->LockBox(&lock,nullptr,0))) LOAD_FAIL("dxt lock");
        const uint8_t* src = static_cast<const uint8_t*>(rt::host_ptr(a[3]));
        uint8_t* out = static_cast<uint8_t*>(lock.pBits);
        copy_texture_rows(out+uint64_t(db.front)*uint32_t(lock.SlicePitch)+uint64_t(db.top/4)*uint32_t(lock.RowPitch)+uint64_t(db.left/4)*bb,
                          uint32_t(lock.RowPitch),uint32_t(lock.SlicePitch),
                          src+uint64_t(sb.front)*slicepitch+uint64_t(sb.top/4)*rowpitch+uint64_t(sb.left/4)*bb,
                          rowpitch,slicepitch,size_t(bx)*bb,by,d);
        dst->UnlockBox();
        return D3D_OK;
    }
    const uint32_t srcb=pixel_bytes(a[4]), dstb=pixel_bytes(uint32_t(desc.Format));
    if(!srcb||!dstb) LOAD_FAIL("unsupported format");
    if(!rowpitch||!slicepitch||uint64_t(sb.right)*srcb>rowpitch||uint64_t(sb.bottom)*rowpitch>slicepitch) LOAD_FAIL("pitch");
    D3DLOCKED_BOX lock{};
    if(FAILED(dst->LockBox(&lock,nullptr,0))) LOAD_FAIL("lock");
    const uint8_t* src=static_cast<const uint8_t*>(rt::host_ptr(a[3]));
    uint8_t* out=static_cast<uint8_t*>(lock.pBits);
    const uint32_t sw=uint32_t(sb.right-sb.left), sh=uint32_t(sb.bottom-sb.top), sd=uint32_t(sb.back-sb.front);
    const uint32_t dw=uint32_t(db.right-db.left), dh=uint32_t(db.bottom-db.top), dd=uint32_t(db.back-db.front);
    // Only formats known to round-trip through decode_pixel/encode_pixel.
    // XRGB formats, for example, force the unused byte to 255.
    if (sw==dw && sh==dh && sd==dd && a[4]==uint32_t(desc.Format) &&
        (a[4]==21 || a[4]==23) && lock.RowPitch>0 && lock.SlicePitch>0) {
        copy_texture_rows(out+uint64_t(db.front)*lock.SlicePitch+uint64_t(db.top)*lock.RowPitch+uint64_t(db.left)*dstb,
                          lock.RowPitch,lock.SlicePitch,
                          src+uint64_t(sb.front)*slicepitch+uint64_t(sb.top)*rowpitch+uint64_t(sb.left)*srcb,
                          rowpitch,slicepitch,size_t(dw)*dstb,dh,dd);
        dst->UnlockBox();
        return D3D_OK;
    }
    for(uint32_t z=0;z<dd;++z) for(uint32_t y=0;y<dh;++y) for(uint32_t x=0;x<dw;++x) {
        const uint32_t sx=uint32_t(sb.left)+uint32_t(uint64_t(x)*sw/dw), sy=uint32_t(sb.top)+uint32_t(uint64_t(y)*sh/dh), sz=uint32_t(sb.front)+uint32_t(uint64_t(z)*sd/dd);
        const uint8_t* sp=src+uint64_t(sz)*slicepitch+uint64_t(sy)*rowpitch+uint64_t(sx)*srcb;
        uint8_t* dp=out+uint64_t(uint32_t(db.front)+z)*uint32_t(lock.SlicePitch)+uint64_t(uint32_t(db.top)+y)*uint32_t(lock.RowPitch)+uint64_t(uint32_t(db.left)+x)*dstb;
        Pixel c{}; if(!decode_pixel(a[4],sp,c)||!encode_pixel(uint32_t(desc.Format),dp,c)) { dst->UnlockBox(); return D3DERR_INVALIDCALL; }
    }
    dst->UnlockBox();
    return D3D_OK;
}

uint32_t transform_plane(const Args& a) {
    if(!a[0]||!a[1]||!a[2]) return 0;
    double m[4][8]{};
    for(int r=0;r<4;++r) { for(int c=0;c<4;++c) m[r][c]=rdf32(a[2]+uint32_t(16*r+4*c)); m[r][r+4]=1.0; }
    for(int c=0;c<4;++c) {
        int pivot=c; for(int r=c+1;r<4;++r) if(std::abs(m[r][c])>std::abs(m[pivot][c])) pivot=r;
        if(std::abs(m[pivot][c])<1e-20) return 0;
        if(pivot!=c) for(int k=0;k<8;++k) std::swap(m[pivot][k],m[c][k]);
        const double d=m[c][c]; for(int k=0;k<8;++k) m[c][k]/=d;
        for(int r=0;r<4;++r) if(r!=c) { const double f=m[r][c]; for(int k=0;k<8;++k) m[r][k]-=f*m[c][k]; }
    }
    double p[4]; for(int i=0;i<4;++i) p[i]=rdf32(a[1]+uint32_t(4*i));
    for(int r=0;r<4;++r) { double v=0; for(int c=0;c<4;++c) v+=m[r][c+4]*p[c]; wrf32(a[0]+uint32_t(4*r),float(v)); }
    return a[0];
}
}  // namespace

// D3DXCompileShader(src, len, defines, include, function, profile, flags, **shader, **errors, **constants)
STDCALL(d3dx9_42, D3DXCompileShader, 10) {
    const char* fn = a.str(4);
    const char* profile = a.str(5);
    for (uint32_t i : {7u, 8u, 9u})
        if (a[i]) wr32(a[i], 0);
    for (const BuiltinShader& s : kBuiltinShaders) {
        if (!fn || !profile || std::strcmp(s.function, fn) || std::strcmp(s.profile, profile)) continue;
        const uint32_t buffer = new_buffer(s.words, s.count * 4);
        if (a[7]) wr32(a[7], buffer);
        if (a[9]) {
            uint32_t data;
            {
                std::lock_guard lk(g_mu);
                data = g_buffers[buffer].data;
            }
            wr32(a[9], new_constant_table(data));
        }
        return D3D_OK;
    }
    rt::log("D3DXCompileShader: no built-in shader for %s %s", profile ? profile : "?", fn ? fn : "?");
    if (a[8]) {
        const std::string msg = std::string("shader compilation is not available: ") + (fn ? fn : "?");
        wr32(a[8], new_buffer(msg.c_str(), uint32_t(msg.size() + 1)));
    }
    return E_FAIL;
}

STDCALL(d3dx9_42, D3DXGetShaderConstantTable, 2) {  // (const DWORD* function, ID3DXConstantTable**)
    if (!a[1]) return D3DERR_INVALIDCALL;
    const uint32_t t = a[0] ? new_constant_table(a[0]) : 0;
    wr32(a[1], t);
    return t ? D3D_OK : E_FAIL;
}

// D3DXGetShaderInputSemantics(function, D3DXSEMANTIC* out, UINT* count): vertex inputs from dcl tokens.
STDCALL(d3dx9_42, D3DXGetShaderInputSemantics, 3) {
    if (!a[0]) return D3DERR_INVALIDCALL;
    uint32_t n = 0;
    for (uint32_t p = a[0] + 4;;) {
        const uint32_t tok = rd32(p);
        if (tok == 0x0000FFFF) break;
        if ((tok & 0xFFFF) == 0xFFFE) {
            p += 4 + (tok >> 16) * 4;
            continue;
        }
        const uint32_t len = (tok >> 24) & 0xF;
        if ((tok & 0xFFFF) == 0x1F) {  // dcl usage, register
            const uint32_t usage = rd32(p + 4), reg = rd32(p + 8);
            const uint32_t type = ((reg >> 28) & 7) | (((reg >> 11) & 3) << 3);
            if (type == 1) {  // input register
                if (a[1]) {
                    wr32(a[1] + 8 * n, usage & 0x1F);
                    wr32(a[1] + 8 * n + 4, (usage >> 16) & 0xF);
                }
                ++n;
            }
        }
        p += 4 + len * 4;
    }
    if (a[2]) wr32(a[2], n);
    return D3D_OK;
}

// D3DXFilterTexture(texture, palette, srcLevel, filter): box-filtered mips for 32-bit 2D textures.
STDCALL(d3dx9_42, D3DXFilterTexture, 4) {
    auto* base = static_cast<IDirect3DBaseTexture9*>(d3d9_host(a[0]));
    if (!base || base->GetType() != D3DRTYPE_TEXTURE) return D3D_OK;
    auto* tex = static_cast<IDirect3DTexture9*>(base);
    const uint32_t src_level = a[2] == 0xFFFFFFFF ? 0 : a[2];
    for (uint32_t level = src_level + 1; level < tex->GetLevelCount(); ++level) {
        D3DSURFACE_DESC sd{}, dd{};
        tex->GetLevelDesc(level - 1, &sd);
        tex->GetLevelDesc(level, &dd);
        if (sd.Format != D3DFMT_A8R8G8B8 && sd.Format != D3DFMT_X8R8G8B8 && sd.Format != D3DFMT_A8B8G8R8) break;
        D3DLOCKED_RECT s{}, d{};
        if (FAILED(tex->LockRect(level - 1, &s, nullptr, D3DLOCK_READONLY))) break;
        if (FAILED(tex->LockRect(level, &d, nullptr, 0))) {
            tex->UnlockRect(level - 1);
            break;
        }
        for (uint32_t y = 0; y < dd.Height; ++y)
            for (uint32_t x = 0; x < dd.Width; ++x) {
                uint32_t acc[4] = {};
                for (uint32_t k = 0; k < 4; ++k) {
                    const uint32_t sx = std::min(sd.Width - 1, 2 * x + (k & 1)), sy = std::min(sd.Height - 1, 2 * y + (k >> 1));
                    const uint8_t* px = static_cast<const uint8_t*>(s.pBits) + sy * s.Pitch + sx * 4;
                    for (int ch = 0; ch < 4; ++ch) acc[ch] += px[ch];
                }
                uint8_t* out = static_cast<uint8_t*>(d.pBits) + y * d.Pitch + x * 4;
                for (int ch = 0; ch < 4; ++ch) out[ch] = uint8_t((acc[ch] + 2) / 4);
            }
        tex->UnlockRect(level);
        tex->UnlockRect(level - 1);
    }
    return D3D_OK;
}

// D3DXFillTexture(texture, LPD3DXFILL2D fn, data): calls the guest function per texel (32-bit formats).
STDCALL(d3dx9_42, D3DXFillTexture, 3) {
    auto* tex = static_cast<IDirect3DTexture9*>(d3d9_host(a[0]));
    if (!tex) return D3DERR_INVALIDCALL;
    const uint32_t scratch = rt::heap_alloc(32);  // out vec4, texcoord vec2, texel size vec2
    for (uint32_t level = 0; level < tex->GetLevelCount(); ++level) {
        D3DSURFACE_DESC dd{};
        tex->GetLevelDesc(level, &dd);
        if (dd.Format != D3DFMT_A8R8G8B8 && dd.Format != D3DFMT_X8R8G8B8) continue;
        D3DLOCKED_RECT d{};
        if (FAILED(tex->LockRect(level, &d, nullptr, 0))) continue;
        const float tw = 1.0f / float(dd.Width), th = 1.0f / float(dd.Height);
        for (uint32_t y = 0; y < dd.Height; ++y)
            for (uint32_t x = 0; x < dd.Width; ++x) {
                const float uv[2] = {(float(x) + 0.5f) * tw, (float(y) + 0.5f) * th}, ts[2] = {tw, th};
                std::memcpy(rt::host_ptr(scratch + 16), uv, 8);
                std::memcpy(rt::host_ptr(scratch + 24), ts, 8);
                callback(c, a[1], {scratch, scratch + 16, scratch + 24, a[2]});
                float v[4];
                std::memcpy(v, rt::host_ptr(scratch), 16);
                auto q = [](float f) { return uint32_t(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
                *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(d.pBits) + y * d.Pitch + x * 4) =
                    (q(v[3]) << 24) | (q(v[0]) << 16) | (q(v[1]) << 8) | q(v[2]);
            }
        tex->UnlockRect(level);
    }
    rt::heap_free(scratch);
    return D3D_OK;
}

STDCALL(d3dx9_42, D3DXSaveSurfaceToFileA, 5) {
    rt::log("D3DXSaveSurfaceToFileA(%s) ignored", a.str(0) ? a.str(0) : "");
    return D3D_OK;
}


STDCALL(d3dx9_40, D3DXCreateEffectPool, 1) {
    if(!a[0]) return D3DERR_INVALIDCALL;
    const uint32_t pool = new_object(effect_pool_vtable(), 0);
    std::lock_guard lk(g_effect_mu);
    g_pool_values.erase(pool);  // a recycled guest address starts a fresh pool
    wr32(a[0], pool);
    return D3D_OK;
}
STDCALL(d3dx9_40, D3DXGetShaderConstantTable, 2) {
    if(!a[1]) return D3DERR_INVALIDCALL;
    const uint32_t t=a[0]?new_constant_table(a[0]):0;
    wr32(a[1],t);
    return t?D3D_OK:E_FAIL;
}
STDCALL(d3dx9_40, D3DXCreateEffect, 9) {
    if (a[7]) wr32(a[7], 0);
    if (a[8]) wr32(a[8], 0);
    if (!a[0] || !a[1] || a[2] < 4 || !a[7]) return D3DERR_INVALIDCALL;

    EffectMeta metadata = parse_effect_metadata(a[1], a[2]);
    // The glyph effect is the only textured GFx pass without UV generators.
    auto has_param = [&](const char* name) {
        return std::any_of(metadata.params.begin(), metadata.params.end(),
            [=](const EffectParam& p) { return !p.annotation && p.name == name; });
    };
    metadata.gfx = has_param("k_mGFxTransform");
    metadata.glyph_pass = metadata.gfx && has_param("tGFxTexture1") && !has_param("k_vGFxTexGen1x");
    EffectShaders shaders;
    if (metadata.parsed) shaders = extract_effect_pass_shaders(a[0], metadata);
    if (!shaders.device) shaders = extract_effect_shaders(a[0], a[1], a[2]);
    const uint32_t effect = new_object(effect_vtable(), 8);
    wr32(effect + 8, a[0]);
    metadata.object = effect;
    if (metadata.parsed) {
        register_effect_handles(metadata);
        prepare_effect_commands(metadata);
    }
    wr32(effect + 12, metadata.parsed && !metadata.techniques.empty() ? metadata.techniques[0].handle : kEffectTechnique);
    wr32(a[7], effect);

    uint32_t effect_number;
    {
        std::lock_guard lk(g_effect_mu);
        g_effects[effect] = shaders;
        auto [meta_it, inserted] = g_effect_meta.emplace(effect, std::move(metadata));
        (void)inserted;
        if (meta_it->second.parsed) {
            for (uint32_t i = 0; i < meta_it->second.params.size(); ++i)
                g_effect_handles[meta_it->second.params[i].handle] = EffectHandleRef{effect, i, EffectHandleType::Parameter, &meta_it->second};
            for (uint32_t i = 0; i < meta_it->second.techniques.size(); ++i)
                g_effect_handles[meta_it->second.techniques[i].handle] = EffectHandleRef{effect, i, EffectHandleType::Technique};
            for (uint32_t i = 0; i < meta_it->second.passes.size(); ++i)
                g_effect_handles[meta_it->second.passes[i].handle] = EffectHandleRef{effect, i, EffectHandleType::Pass};
        }
        EffectMeta& em = meta_it->second;
        em.pool = a[6];
        uint32_t shared_count = 0, seeded = 0;
        if (em.parsed) {
            for (uint32_t i = 0; i < em.params.size(); ++i) {
                EffectParam& p = em.params[i];
                if (p.annotation) continue;
                if (p.name == "k_mObjectToClip") em.clip = i;
                if (p.name == "k_mObjectToClip_Previous") em.previous_clip = i;
                if (!em.pool || !(p.flags & kParamShared)) continue;
                const std::string& key = p.full_name.empty() ? p.name : p.full_name;
                if (key.empty()) continue;
                auto& slot = g_pool_values[em.pool][key];
                if (!slot) slot = std::make_shared<d3d9::SharedValue>();
                p.shared = slot;
                ++shared_count;
                if (slot->written) ++seeded;
            }
        }
        static uint32_t pool_logs = 0;
        if (pool_logs < 24) {
            ++pool_logs;
            rt::log("fx: effect %08X pool %08X shared params %u seeded %u", effect, em.pool, shared_count, seeded);
        }
        effect_number = ++g_effect_create_count;
    }
    if (effect_number <= 8) {
        const uint32_t head0 = rd32(a[1]);
        const uint32_t head1 = a[2] >= 8 ? rd32(a[1] + 4) : 0;
        const uint32_t head2 = a[2] >= 12 ? rd32(a[1] + 8) : 0;
        std::string first_technique;
        uint32_t param_count = 0, technique_count = 0, total_params = 0, pass_count = 0;
        uint32_t object_count = 0, parse_success = 0, parse_valid = 0, parse_failure_code = 0, parse_failure_offset = 0;
        uint32_t parse_cursor = 0, expected_params = 0, expected_techniques = 0;
        uint32_t vertex_bytes = shaders.vertex_bytes, vertex_offset = shaders.vertex_offset;
        uint32_t pixel_bytes = shaders.pixel_bytes, pixel_offset = shaders.pixel_offset;
        if (!shaders.pass_shaders.empty()) {
            const EffectPassShaders& first = shaders.pass_shaders[0];
            vertex_bytes = first.vertex_bytes; vertex_offset = first.vertex_offset;
            pixel_bytes = first.pixel_bytes; pixel_offset = first.pixel_offset;
        }
        {
            std::lock_guard lk(g_effect_mu);
            const auto it = g_effect_meta.find(effect);
            if (it != g_effect_meta.end()) {
                const EffectMeta& m = it->second;
                parse_success = m.parsed;
                parse_valid = m.parse_valid;
                parse_failure_code = m.parse_failure_code;
                parse_failure_offset = m.parse_failure_offset;
                parse_cursor = m.parse_cursor;
                expected_params = m.expected_params;
                expected_techniques = m.expected_techniques;
                param_count = uint32_t(m.root_params.size());
                total_params = uint32_t(m.params.size());
                technique_count = uint32_t(m.techniques.size());
                pass_count = uint32_t(m.passes.size());
                object_count = uint32_t(m.objects.size());
                if (!m.techniques.empty()) first_technique = m.techniques[0].name;
            }
        }
        rt::log("D3DXCreateEffect #%u: %u bytes head=%08X/%08X/%08X parsed=%u valid=%u fail=%u@+0x%X cursor=0x%X roots=%u/%u params=%u techniques=%u/%u passes=%u objects=%u first=%s VS %u@+0x%X PS %u@+0x%X", effect_number, a[2], head0, head1, head2, parse_success, parse_valid, parse_failure_code, parse_failure_offset, parse_cursor, param_count, expected_params, total_params, technique_count, expected_techniques, pass_count, object_count, first_technique.c_str(), vertex_bytes, vertex_offset, pixel_bytes, pixel_offset);
    }
    return D3D_OK;
}
STDCALL(d3dx9_40, D3DXPlaneTransform, 3) { return transform_plane(a); }
STDCALL(d3dx9_40, D3DXLoadSurfaceFromMemory, 10) {
    const uint32_t hr = load_surface_from_memory(a);
    static const bool log = std::getenv("FEAR2_LOG_TEXTURES") != nullptr;
    if (log || hr) rt::log("tex: D3DXLoadSurfaceFromMemory dst %08X srcfmt %u pitch %u -> %08X %s", a[0], a[4], a[5], hr, g_load_fail);
    return hr;
}
STDCALL(d3dx9_40, D3DXLoadVolumeFromMemory, 11) {
    const uint32_t hr = load_volume_from_memory(a);
    static const bool log = std::getenv("FEAR2_LOG_TEXTURES") != nullptr;
    if (log || hr) rt::log("tex: D3DXLoadVolumeFromMemory dst %08X srcfmt %u pitch %u/%u -> %08X %s", a[0], a[4], a[5], a[6], hr, g_load_fail);
    static int detail = 0;
    if (log && detail++ < 40) {
        // Volume diagnostics: boxes, source sample mean, destination desc and readback mean.
        auto box_str = [](uint32_t p) {
            char b[96];
            if (!p) return std::string("null");
            std::snprintf(b, sizeof b, "L%d T%d R%d B%d F%d K%d", int32_t(rd32(p)), int32_t(rd32(p+4)), int32_t(rd32(p+8)),
                          int32_t(rd32(p+12)), int32_t(rd32(p+16)), int32_t(rd32(p+20)));
            return std::string(b);
        };
        uint64_t src_sum = 0, src_nz = 0;
        // Whole source volume: slice pitch * depth of the source box (or the destination depth).
        const uint32_t sdepth = a[8] ? uint32_t(int32_t(rd32(a[8]+20)) - int32_t(rd32(a[8]+16))) : 1u;
        const uint32_t n = uint32_t(std::min<uint64_t>(uint64_t(a[6]) * std::max(1u, sdepth), 64u << 20));
        if (a[3] && n) {
            const uint8_t* s = static_cast<const uint8_t*>(rt::host_ptr(a[3]));
            for (uint32_t i = 0; i < n; ++i) { src_sum += s[i]; src_nz += s[i] != 0; }
        }
        auto* dst = static_cast<IDirect3DVolume9*>(d3d9_host(a[0]));
        D3DVOLUME_DESC d{};
        uint64_t dst_sum = 0, dst_nz = 0;
        HRESULT lhr = E_FAIL;
        if (dst && SUCCEEDED(dst->GetDesc(&d))) {
            D3DLOCKED_BOX lb{};
            lhr = dst->LockBox(&lb, nullptr, D3DLOCK_READONLY);
            if (SUCCEEDED(lhr)) {
                const uint8_t* p = static_cast<const uint8_t*>(lb.pBits);
                const uint32_t m = uint32_t(std::min<uint64_t>(uint64_t(lb.SlicePitch) * d.Depth, 64u << 20));
                for (uint32_t i = 0; i < m; ++i) { dst_sum += p[i]; dst_nz += p[i] != 0; }
                dst->UnlockBox();
            }
        }
        rt::log("vol: D3DXLoadVolume dst %08X %ux%ux%u fmt %u pool %u usage %X dstbox %s srcbox %s src %08X pitch %u/%u "
                "src-all nz %llu sum %llu | dst-all lock %08X nz %llu sum %llu -> %08X",
                a[0], d.Width, d.Height, d.Depth, unsigned(d.Format), unsigned(d.Pool), unsigned(d.Usage), box_str(a[2]).c_str(),
                box_str(a[8]).c_str(), a[3], a[5], a[6], (unsigned long long)src_nz, (unsigned long long)src_sum, uint32_t(lhr),
                (unsigned long long)dst_nz, (unsigned long long)dst_sum, hr);
    }
    return hr;
}
STDCALL(d3dx9_40, D3DXSaveSurfaceToFileA, 5) {
    rt::log("D3DXSaveSurfaceToFileA(%s) ignored",a.str(0)?a.str(0):"");
    return D3D_OK;
}
