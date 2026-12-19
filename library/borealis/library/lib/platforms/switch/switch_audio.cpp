/*
    Copyright 2021 natinusala
    Copyright 2020-2021 p-sam

    Licensed under the Apache License, Version 2.0 (the "License");
    you may not use this file except in compliance with the License.
    You may obtain a copy of the License at

        http://www.apache.org/licenses/LICENSE-2.0

    Unless required by applicable law or agreed to in writing, software
    distributed under the License is distributed on an "AS IS" BASIS,
    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
    See the License for the specific language governing permissions and
    limitations under the License.
*/

#include <borealis/platforms/switch/ui_pcm.hpp>
#include <cstring>
#include <cstdlib>
#include <borealis/platforms/switch/switch_audio.hpp>

namespace brls
{

#define QLAUNCH_PID 0x0100000000001000
#define QLAUNCH_MOUNT_POINT "qlaunch"
#define BFSAR_PATH "/sound/qlaunch.bfsar"

const char* const SOUNDS_MAP[_SOUND_MAX] = {
    "", // SOUND_NONE
    "SeBtnFocus", // SOUND_FOCUS_CHANGE
    "SeKeyErrorCursor", // SOUND_FOCUS_ERROR
    "SeBtnDecide", // SOUND_CLICK
    "SeFooterDecideFinish", // SOUND_BACK
    "SeNaviFocus", // SOUND_FOCUS_SIDEBAR
    "SeKeyError", // SOUND_CLICK_ERROR
    "SeUnlockKeyZR", // SOUND_HONK
    "SeNaviDecide", // SOUND_CLICK_SIDEBAR
    "SeTouchUnfocus", // SOUND_TOUCH_UNFOCUS
    "SeTouch", // SOUND_TOUCH
    "SeSliderTickOver", // SOUND_SLIDER_TICK
    "SeSliderRelease" // SOUND_SLIDER_RELEASE
};

namespace {
using ui_pcm::Samples;

Samples readWave(const PLSR_BFWAV& wave)
{
    PLSR_BFWAVInfo info{};
    if (PLSR_RC_FAILED(plsrBFWAVReadInfo(&wave, &info))) return {};
    const auto channels = info.channelInfoTable.info.count;
    if (!channels || channels > 2 || info.sampleRate < 8000 || info.sampleRate > 96000 ||
        !info.sampleCount || info.sampleCount > info.sampleRate * 2) return {};
    size_t bytes = 0;
    switch (info.format) {
        case PLSR_BFWAVFormat_PCM_8: bytes = info.sampleCount; break;
        case PLSR_BFWAVFormat_PCM_16: bytes = info.sampleCount * 2; break;
        case PLSR_BFWAVFormat_DSP_ADPCM: bytes = (info.sampleCount + 13) / 14 * 8; break;
        default: return {};
    }
    Samples decoded[2];
    std::vector<uint8_t> raw(bytes);
    for (unsigned channel = 0; channel < channels; ++channel) {
        PLSR_BFWAVChannelInfo source{};
        if (PLSR_RC_FAILED(plsrBFWAVReadChannelInfo(&wave, &info.channelInfoTable, channel, &source)) ||
            source.dataOffset > wave.headerInfo.fileSize || bytes > wave.headerInfo.fileSize - source.dataOffset ||
            PLSR_RC_FAILED(plsrArchiveReadAt(&wave.ar, source.dataOffset, raw.data(), bytes))) return {};
        auto& samples = decoded[channel];
        samples.resize(info.sampleCount);
        if (info.format == PLSR_BFWAVFormat_PCM_16)
            std::memcpy(samples.data(), raw.data(), bytes);
        else if (info.format == PLSR_BFWAVFormat_PCM_8)
            std::transform(raw.begin(), raw.end(), samples.begin(), [](uint8_t value) { return int8_t(value) * 256; });
        else if (!ui_pcm::decodeDsp(raw, source.adpcmInfo.coeffs, source.adpcmInfo.main.yn1,
                     source.adpcmInfo.main.yn2, samples)) return {};
    }
    return ui_pcm::stereo(decoded[0], decoded[channels - 1], info.sampleRate);
}

Samples readSound(const PLSR_BFSAR& archive, const char* name)
{
    PLSR_BFSARStringSearchInfo entry{};
    PLSR_BFSARSoundInfo sound{};
    PLSR_BFSARFileInfo file{};
    PLSR_BFWSD description{};
    if (PLSR_RC_FAILED(plsrBFSARStringSearch(&archive, name, &entry)) ||
        entry.itemId.type != PLSR_BFSARItemType_Sound ||
        PLSR_RC_FAILED(plsrBFSARSoundGet(&archive, entry.itemId.index, &sound)) ||
        sound.type != PLSR_BFSARSoundType_Wave ||
        PLSR_RC_FAILED(plsrBFSARFileScan(&archive, sound.fileIndex, &file)) ||
        file.type != PLSR_BFSARFileInfoType_Internal ||
        PLSR_RC_FAILED(plsrBFWSDOpenInside(&archive.ar, file.internal.offset, &description))) return {};
    PLSR_BFWSDSoundDataInfo data{};
    PLSR_BFWSDNoteInfo note{};
    PLSR_BFWSDWaveId waveId{};
    const bool found = PLSR_RC_SUCCEEDED(plsrBFWSDSoundDataGet(&description, sound.wave.index, &data)) &&
        PLSR_RC_SUCCEEDED(plsrBFWSDSoundDataNoteGet(&description, &data.noteInfoTable, 0, &note)) &&
        PLSR_RC_SUCCEEDED(plsrBFWSDWaveIdListGetEntry(&description, note.waveIdIndex, &waveId));
    plsrBFWSDClose(&description);
    PLSR_BFSARWaveArchiveInfo waveInfo{};
    PLSR_BFWAR waves{};
    if (!found || waveId.archiveItemId.type != PLSR_BFSARItemType_WaveArchive ||
        PLSR_RC_FAILED(plsrBFSARWaveArchiveGet(&archive, waveId.archiveItemId.index, &waveInfo)) ||
        PLSR_RC_FAILED(plsrBFSARWaveArchiveOpen(&archive, &waveInfo, &waves))) return {};
    PLSR_BFWARFileInfo location{};
    PLSR_BFWAV wave{};
    Samples samples;
    if (PLSR_RC_SUCCEEDED(plsrBFWARFileGet(&waves, waveId.index, &location)) &&
        PLSR_RC_SUCCEEDED(plsrBFWAVOpenInside(&waves.ar, location.offset, &wave))) {
        samples = readWave(wave);
        plsrBFWAVClose(&wave);
    }
    plsrBFWARClose(&waves);
    return samples;
}
}

SwitchAudioPlayer::SwitchAudioPlayer()
{
    if (R_FAILED(romfsMountDataStorageFromProgram(QLAUNCH_PID, QLAUNCH_MOUNT_POINT))) return;
    PLSR_BFSAR archive{};
    size_t capacity = 0;
    if (PLSR_RC_SUCCEEDED(plsrBFSAROpen(QLAUNCH_MOUNT_POINT ":" BFSAR_PATH, &archive))) {
        for (size_t index = 1; index < _SOUND_MAX; ++index) {
            sounds[index] = readSound(archive, SOUNDS_MAP[index]);
            capacity = std::max(capacity, sounds[index].size() * sizeof(int16_t));
        }
        plsrBFSARClose(&archive);
    }
    romfsUnmount(QLAUNCH_MOUNT_POINT);
    if (!capacity || R_FAILED(audoutInitialize())) return;
    output.buffer_size = (capacity + 4095) & ~size_t(4095);
    output.buffer = memalign(4096, output.buffer_size);
    if (!output.buffer || audoutGetSampleRate() != 48000 || audoutGetChannelCount() != 2 ||
        audoutGetPcmFormat() != PcmFormat_Int16 || R_FAILED(audoutStartAudioOut())) {
        audoutExit();
        std::free(output.buffer);
        output.buffer = nullptr;
        return;
    }
    init = true;
}

bool SwitchAudioPlayer::load(enum Sound sound)
{
    return sound == SOUND_NONE || (init && sound > SOUND_NONE && sound < _SOUND_MAX && !sounds[sound].empty());
}

bool SwitchAudioPlayer::play(enum Sound sound, float)
{
    if (sound == SOUND_NONE || SwitchPlaybackQuiet::active()) return true;
    if (!load(sound)) return false;
    if (busy) {
        AudioOutBuffer* released = nullptr;
        u32 count = 0;
        if (R_FAILED(audoutGetReleasedAudioOutBuffer(&released, &count)) || !count || released != &output)
            return false;
        busy = false;
    }
    const auto& samples = sounds[sound];
    output.data_size = samples.size() * sizeof(int16_t);
    std::memcpy(output.buffer, samples.data(), output.data_size);
    armDCacheFlush(output.buffer, output.data_size);
    busy = R_SUCCEEDED(audoutAppendAudioOutBuffer(&output));
    return busy;
}

SwitchAudioPlayer::~SwitchAudioPlayer()
{
    if (!init) return;
    audoutStopAudioOut();
    audoutExit();
    std::free(output.buffer);
}

} // namespace brls
