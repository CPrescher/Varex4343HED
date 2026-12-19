#include "server.h"
#include <plog/Log.h>
#include <cstring>
#include <stdexcept>

namespace {
	struct AddrInfoGuard {
		addrinfo* ptr;
		explicit AddrInfoGuard(addrinfo* p) : ptr(p) {}
		~AddrInfoGuard() {
			if (ptr != nullptr) {
				freeaddrinfo(ptr);
			}
		}
		AddrInfoGuard(const AddrInfoGuard&) = delete;
		AddrInfoGuard& operator=(const AddrInfoGuard&) = delete;
	};
}

long start_WSA()
// Runs the WSAStartup function with correct parameters and thus initiates the
// Winsock DLL.
{
	WSAData win_socket_data;
	WORD dll_version = MAKEWORD(2, 2);
	return WSAStartup(dll_version, &win_socket_data);
}

void get_addressinfo(
	const char* address,
	const char* port,
	addrinfo*& server_info
)
// Resolves an IPv4 address/hostname and port into an addrinfo linked list.
// Caller is responsible for freeing server_info via freeaddrinfo().
{
	server_info = nullptr;
	struct addrinfo hints;
	std::memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;

	int status = getaddrinfo(address, port, &hints, &server_info);
	if (status != 0) {
		throw std::runtime_error(std::string("getaddrinfo error: ") + gai_strerrorA(status));
	}
}

SOCKET start_listening(addrinfo* server_info)
// Starts listening on the given server_info specification.
{
	SOCKET s = socket(server_info->ai_family, server_info->ai_socktype, server_info->ai_protocol);
	if (s == INVALID_SOCKET) {
		throw std::runtime_error("Could not create listening socket! WSA error: " + std::to_string(WSAGetLastError()));
	}

	if (bind(s, server_info->ai_addr, static_cast<int>(server_info->ai_addrlen)) == SOCKET_ERROR) {
		int err = WSAGetLastError();
		closesocket(s);
		throw std::runtime_error("Could not bind socket! WSA error: " + std::to_string(err));
	}

	if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
		int err = WSAGetLastError();
		closesocket(s);
		throw std::runtime_error("Could not start listening on socket! WSA error: " + std::to_string(err));
	}

	PLOGD << "Socket starts listening!";
	return s;
}

SOCKET start_server(const char* address, const char* port)
// Creates a socket listening on given address and port.
{
	addrinfo* servinfo = nullptr;
	get_addressinfo(address, port, servinfo);
	AddrInfoGuard guard(servinfo);
	return start_listening(servinfo);
}

SOCKET connect_to_server(const char* address, const char* port, StreamDeadline deadline)
// Creates a socket connected to a server with given address and port.
{
	addrinfo* server_info = nullptr;
	get_addressinfo(address, port, server_info);
	AddrInfoGuard guard(server_info);
	return create_client_socket(server_info, deadline);
}

// One monotonic budget across addresses, partial writes, header, pixels and retry.
static bool wait_writable(SOCKET s, StreamDeadline deadline)
{
	const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
		deadline - StreamClock::now()).count();
	if (us <= 0) {
		WSASetLastError(WSAETIMEDOUT);
		return false;
	}
	timeval tv;
	tv.tv_sec = static_cast<long>(us / 1000000);
	tv.tv_usec = static_cast<long>(us % 1000000);
	fd_set writes, errors;
	FD_ZERO(&writes);
	FD_ZERO(&errors);
	FD_SET(s, &writes);
	FD_SET(s, &errors);
	const int result = select(0, nullptr, &writes, &errors, &tv);
	if (result == SOCKET_ERROR) return false;
	if (result == 0) {
		WSASetLastError(WSAETIMEDOUT);
		return false;
	}
	int error = 0;
	int len = sizeof(error);
	if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) != 0)
		return false;
	if (error || FD_ISSET(s, &errors) || !FD_ISSET(s, &writes)) {
		WSASetLastError(error ? error : WSAECONNABORTED);
		return false;
	}
	return true;
}

bool send_stream_until(SOCKET s, const char* data, size_t length, StreamDeadline deadline)
{
	const size_t max_chunk = 8 * 1024 * 1024;
	while (length) {
		if (StreamClock::now() >= deadline) {
			WSASetLastError(WSAETIMEDOUT);
			return false;
		}
		const int n = send(s, data, static_cast<int>(length < max_chunk ? length : max_chunk), 0);
		if (n == SOCKET_ERROR) {
			if (WSAGetLastError() != WSAEWOULDBLOCK || !wait_writable(s, deadline))
				return false;
			continue;
		}
		if (n == 0) {
			WSASetLastError(WSAECONNRESET);
			return false;
		}
		data += n;
		length -= n;
	}
	return true;
}

SOCKET create_client_socket(addrinfo* server_info, StreamDeadline deadline)
{
	int last_err = 0;
	for (addrinfo* p = server_info; p != nullptr; p = p->ai_next) {
		if (StreamClock::now() >= deadline) {
			last_err = WSAETIMEDOUT;
			break;
		}
		SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
		if (s == INVALID_SOCKET) {
			last_err = WSAGetLastError();
			continue;
		}

		BOOL enable = TRUE;
		int sndbuf = 2880 * 2880 * 2 + 1024;
		auto set_option = [s](int level, int option, int value) {
			if (setsockopt(s, level, option, reinterpret_cast<const char*>(&value), sizeof(value)) != 0) {
				const int err = WSAGetLastError();
				PLOGW << "Streaming socket option " << option << " failed, WSA=" << err;
			}
		};
		set_option(IPPROTO_TCP, TCP_NODELAY, enable);
		set_option(SOL_SOCKET, SO_KEEPALIVE, enable);
		set_option(SOL_SOCKET, SO_SNDBUF, sndbuf);
		u_long nonblocking = 1;
		if (ioctlsocket(s, FIONBIO, &nonblocking) != 0) {
			last_err = WSAGetLastError();
			closesocket(s);
			continue;
		}
		if (connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) != 0) {
			last_err = WSAGetLastError();
			if (last_err != WSAEWOULDBLOCK && last_err != WSAEINPROGRESS) {
				closesocket(s);
				continue;
			}
			if (!wait_writable(s, deadline)) {
				last_err = WSAGetLastError();
				closesocket(s);
				continue;
			}
		}
		return s;
	}

	throw std::runtime_error("Could not connect to server! WSA error: " + std::to_string(last_err));
}

SOCKET accept_client(SOCKET server_socket)
// Waits for a client to connect and returns SOCKET value after one has connected.
{
	PLOGD << "Waiting for new connection.";

	struct sockaddr_in client_address;
	socklen_t addr_size = sizeof(client_address);

	SOCKET accepted_socket = accept(server_socket, reinterpret_cast<struct sockaddr*>(&client_address), &addr_size);
	if (accepted_socket == INVALID_SOCKET) {
		throw std::runtime_error("Error in accepting connection! WSA error: " + std::to_string(WSAGetLastError()));
	}

	// Disables the Nagle algorithm for send coalescing:
	BOOL nodelay = TRUE;
	setsockopt(accepted_socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

	return accepted_socket;
}

std::string get_client_ip(SOCKET s)
// Reads out the IP of a connected socket and returns it as a string.
{
	struct sockaddr_in client_address;
	socklen_t addr_size = sizeof(client_address);
	if (getpeername(s, reinterpret_cast<struct sockaddr*>(&client_address), &addr_size) != 0) {
		throw std::runtime_error("Could not read client ip.");
	}
	char clientip[INET_ADDRSTRLEN] = {};
	if (inet_ntop(AF_INET, &client_address.sin_addr, clientip, sizeof(clientip)) == nullptr) {
		throw std::runtime_error("Could not format client ip.");
	}
	return std::string(clientip);
}

bool send_all(SOCKET s, const char* data, size_t length)
// Sends all `length` bytes over TCP, looping on partial sends.
{
	if (s == INVALID_SOCKET) {
		return false;
	}
	const size_t max_chunk = 8 * 1024 * 1024; // well within Winsock int limit
	size_t total_sent = 0;
	while (total_sent < length) {
		size_t remaining = length - total_sent;
		int to_send = static_cast<int>(remaining < max_chunk ? remaining : max_chunk);
		int sent = send(s, data + total_sent, to_send, 0);
		if (sent == SOCKET_ERROR || sent == 0) {
			return false;
		}
		total_sent += static_cast<size_t>(sent);
	}
	return true;
}

bool is_socket_closed_by_peer(SOCKET s)
// Non-blocking check to see if the remote end closed or reset the TCP connection.
{
	if (s == INVALID_SOCKET) {
		return true;
	}
	fd_set readfds;
	FD_ZERO(&readfds);
	FD_SET(s, &readfds);
	timeval tv;
	tv.tv_sec = 0;
	tv.tv_usec = 0;

	int ready = select(0, &readfds, nullptr, nullptr, &tv);
	if (ready == SOCKET_ERROR) {
		return true;
	}
	if (ready > 0 && FD_ISSET(s, &readfds)) {
		char peek_byte = 0;
		int ret = recv(s, &peek_byte, 1, MSG_PEEK);
		if (ret <= 0) {
			return true; // 0 = clean EOF (FIN), SOCKET_ERROR = reset/error
		}
	}
	return false;
}
