#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstddef>
#include <string>

enum class SerialStatus {
	Ok = 0,
	Timeout,
	Error
};

HANDLE open_port(LPCWSTR PortSpecifier);
void close_port(HANDLE hPort);
bool set_dcb(HANDLE hPort, DCB* out_dcb = nullptr);

SerialStatus read_byte(HANDLE hPort, char& out_byte);
SerialStatus align_to_start(HANDLE hPort, size_t max_skip = 128);
SerialStatus read_until_etx(HANDLE hPort, std::string& payload, size_t max_len = 64);

constexpr char stx = '\x02';
constexpr char etx = '\x03';
