/*------------------------------------------------------/
/ Copyright (c) 2021, Elehobica
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#pragma once

#include "PlayAudio.h"
#include "WavDecoder.h"

//=================================
// Definition of PlayWav Class
//=================================
// PlayAudio with the WAV decoder (decoding itself is in WavDecoder)
class PlayWav : public PlayAudio
{
public:
    PlayWav();
    ~PlayWav();
protected:
    WavDecoder wav;
};
