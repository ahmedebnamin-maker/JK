#pragma once
// A token nobody can guess: bytes from the operating system's secure random source
// (BCryptGenRandom on Windows, /dev/urandom elsewhere), as lower-case hex.
// (std::random_device is NOT used: on some MinGW builds it is predictable.)

#include <cstddef>
#include <string>

std::string randomHexToken(std::size_t bytes = 16);   // 16 bytes = 128 bits = 32 characters; throws std::runtime_error on failure
