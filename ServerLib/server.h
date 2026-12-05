#pragma once

// We need to add "Ws2_32.lib" to the LINKER settings:
#pragma comment(lib, "Ws2_32.lib")

// Socket header files (WinSock2 must come before Windows.h)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>
#include <cstddef>
#include <iostream>
#include <string>

#define SCK_VERSION2 0x0202

long start_WSA();
void get_addressinfo(const char* address, const char* port, addrinfo*& servinfo);
std::string get_client_ip(SOCKET s);

SOCKET start_listening(addrinfo* servinfo);
SOCKET start_server(const char* address, const char* port);
SOCKET accept_client(SOCKET server_socket);

SOCKET connect_to_server(const char* address, const char* port);
SOCKET create_client_socket(addrinfo* server_info);

bool send_all(SOCKET s, const char* data, size_t length);
bool is_socket_closed_by_peer(SOCKET s);
