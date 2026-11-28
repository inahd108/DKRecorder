#pragma once

// Short audio cues. They confirm a clip saved from inside a full-screen game without an overlay window,
// which could knock the game out of independent flip.
namespace dk::platform {

void playClipSaved();  // two soft rising tones
void playClipFailed(); // one low tone

} // namespace dk::platform
