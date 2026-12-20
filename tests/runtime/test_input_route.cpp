// Set FEAR2_DATA_DIR to a directory containing an existing input-route.bin.
// Read-only regression check for recorded controller routes across poll rates.
#include "../../shims/input/input_tape.h"
#include <cassert>
#include <vector>

int main() {
    using switch_ui::InputTape;
    InputTape run;
    for (unsigned hz : {120, 60, 40, 30, 22}) {
        assert(run.arm(InputTape::Playing));
        std::vector<uint64_t> expected, actual;
        for (const auto& s : run.samples)
            if (expected.empty() || s.buttons!=expected.back()) expected.push_back(s.buttons);
        uint64_t offset=0;
        for (unsigned i=0; ; ++i) {
            const uint64_t ms=uint64_t(i)*1000/hz;
            InputTape::Sample output{};
            if (!offset && ms>=90000 && ms<run.duration) {
                assert(run.toggleManual(1000+ms));
                InputTape::Sample manual{123,100,200,300,400,0,0};
                auto index=run.cursor;
                assert(run.tick(1000+ms+5000,manual));
                assert(run.cursor==index && manual.buttons==123 && manual.rx==300);
                offset=10000;
                assert(run.toggleManual(1000+ms+offset));
                assert(run.mode==InputTape::Playing);
            }
            if (!run.tick(1000+ms+offset,output)) {
                assert(ms>=run.duration && run.mode==InputTape::Idle && run.result==InputTape::Finished);
                break;
            }
            assert(ms<run.duration && output.ms<=ms);
            if (actual.empty() || actual.back()!=output.buttons) actual.push_back(output.buttons);
        }
        std::printf("%u Hz, %u ms, %zu/%zu button states, exact sequence %s\n",
            hz,run.duration,actual.size(),expected.size(),actual==expected ? "yes":"no");
    }
}
