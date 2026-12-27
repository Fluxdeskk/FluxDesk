#pragma once
#include <string>
// Sets up or removes the camera that programs on this PC can choose. See screencamera.cpp.
bool installCamera();
bool removeCamera();
// Writes a file that this program carries. Fails if it exists. See screen.cpp.
bool unpackResource(int number,const std::wstring &path);
