#include <borealis/platforms/switch/ui_pcm.hpp>
#include <cassert>
#include <iostream>

int main() {
    using namespace brls::ui_pcm;
    uint16_t coefficients[16]{};
    coefficients[2] = 2048;
    Samples output(15);
    std::vector<uint8_t> bytes{0, 0x78, 0x1f, 0, 0, 0, 0, 0x03, 0x11, 0x20, 0, 0, 0, 0, 0, 0};
    assert(decodeDsp(bytes, coefficients, 0, 0, output));
    assert(output[0] == 7 && output[1] == -8 && output[2] == 1 && output[3] == -1);
    assert(output[13] == 3 && output[14] == 7);
    bytes[0] = 0x80;
    assert(!decodeDsp(bytes, coefficients, 0, 0, output));
    bytes[0] = 0x1f;
    assert(decodeDsp(bytes, coefficients, 32767, 0, output));
    assert(output[0] == 32767 && output[1] == -32768);
    bytes.pop_back();
    assert(!decodeDsp(bytes, coefficients, 0, 0, output));
    Samples left(240, 20000), right(240, -20000);
    auto pcm = stereo(left, right, 24000);
    assert(pcm.size() == 960 && pcm.front() == 0 && pcm.back() == 0);
    assert(pcm[200] == 10000 && pcm[201] == -10000);
    assert(stereo(left, left, 48000).size() == 480);
    assert(stereo(left, {}, 48000).empty() && stereo(left, right, 0).empty());
    std::cout << "DSP frames, signed samples, clamp, invalid data, stereo resampling and fades passed\n";
}
