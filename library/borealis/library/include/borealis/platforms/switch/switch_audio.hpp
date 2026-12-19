/*
    Copyright 2021 natinusala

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

#pragma once

#include <pulsar.h>
#include <vector>

#include <borealis/core/audio.hpp>

namespace brls
{

class SwitchPlaybackQuiet
{
  public:
    SwitchPlaybackQuiet() { ++depth; }
    ~SwitchPlaybackQuiet() { --depth; }
    SwitchPlaybackQuiet(const SwitchPlaybackQuiet&) = delete;
    SwitchPlaybackQuiet& operator=(const SwitchPlaybackQuiet&) = delete;
    static bool active() { return depth != 0; }
  private:
    inline static unsigned depth = 0;
};

class SwitchAudioPlayer : public AudioPlayer
{
  public:
    SwitchAudioPlayer();
    ~SwitchAudioPlayer();

    bool load(enum Sound sound) override;
    bool play(enum Sound sound, float pitch) override;

  private:
    bool init = false;
    bool busy = false;
    AudioOutBuffer output{};
    std::vector<int16_t> sounds[_SOUND_MAX];
};

} //namespace brls
