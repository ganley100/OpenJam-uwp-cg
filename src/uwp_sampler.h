// NBA JAM: On Fire Edition - where the console's CPU time goes
//
// See uwp_sampler.cpp.

#pragma once

namespace rex {
class Runtime;
}

// Starts sampling the game's threads into LocalState\profile.txt. Once,
// after setup.
void NbaSamplerStart(rex::Runtime* runtime);
