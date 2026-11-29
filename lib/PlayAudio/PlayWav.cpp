/*------------------------------------------------------/
/ Copyright (c) 2021, Elehobica
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#include "PlayWav.h"

PlayWav::PlayWav() : PlayAudio()
{
    setDecoder(&wav);
}

PlayWav::~PlayWav()
{
}
