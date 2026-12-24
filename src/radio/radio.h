#pragma once
#include "radio/cover.h"
// Skyline Radio: plays the owner's own music files (MP3, FLAC, WAV) from <home>music\ through miniaudio, outside the
// game's audio engine. All miniaudio calls run on one worker thread; Shutdown joins it (no code of ours keeps running
// after a core unload). The game side (muting the car radio) is in features/skyline_radio.cpp.
#include <cstdint>
#include <string>
#include <vector>

namespace radio {

void Init();      // starts the worker (no audio device until the first Play)
void Shutdown();  // stops playback, closes the device, joins the worker

void Play(int track = -1);  // -1: the current track (or a first one)
void Stop();
void Next();
void Previous();
void Rescan();
void SetVolume(float v);  // 0..1
void SetShuffle(bool on);
void SetNormalize(bool on);  // even loudness across songs (on by default)
void SetLevel(float db);     // the level even loudness aims for, dBFS (-24..-6, default -12)
// In the car (Skyline Station tuned): the music goes into the game's radio stream (ReadForGame) instead of our device.
void SetToGame(bool on);
uint64_t ShortFrames();  // frames given as silence while a song played (its decoder behind)
// Game audio thread: our next `frames` frames into the game's samples, times `gain`. False = not ours now.
bool ReadForGame(float* samples, uint32_t channels, size_t frames, float gain);
void SetPaused(bool paused);  // paused by the game state (vehicle-only mode); keeps the position
// Also paused while this returns true (the game's pause menu / map); called on the radio thread every 200 ms.
void SetGamePausedProbe(bool (*probe)());

bool Playing();           // started by the user (true while auto-paused too)
int Current();            // track index, -1 none
std::vector<std::string> Tracks(std::vector<std::string>* full = nullptr);  // display names; full: the same in any playlist
// The current track's cover (cover.h) if it is not number `have`; false = nothing new. Empty pixels = it has none.
bool Cover(uint32_t& have, std::vector<uint8_t>& pixels);
std::string Title();                // the current track's display name, "" = none
Tags Song();                        // the current track's title and artist (tags, else its file name)
std::string Folder();            // the music folder (ends in a slash)
std::string DefaultFolder();     // the music folder in the Skyline home
void SetFolder(std::string dir); // remembered in <home>/settings/radio.ini; rescans (and restarts if playing)
// Playlists = the music folder's subfolders (songs anywhere below them). "" = all songs. Remembered in radio.ini;
// changing the folder goes back to all songs.
std::vector<std::pair<std::string, int>> Playlists();  // name, songs
std::string Playlist();
int TotalTracks();  // every song in the folder
void SetPlaylist(const std::string& name);  // restarts playback if playing

}  // namespace radio
