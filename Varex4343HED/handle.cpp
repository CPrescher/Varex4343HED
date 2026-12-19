#include "handle.h"
#include <plog/Log.h>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using std::string;
using std::vector;

namespace {
	constexpr int c_recv_buffer_size = 512;
	constexpr size_t c_max_pending_size = 4096;

	struct SocketGuard {
		SOCKET s;
		explicit SocketGuard(SOCKET sock) : s(sock) {}
		~SocketGuard() {
			if (s != INVALID_SOCKET) {
				closesocket(s);
			}
		}
		SocketGuard(const SocketGuard&) = delete;
		SocketGuard& operator=(const SocketGuard&) = delete;
	};
}

void handle_connection(SOCKET s, DetectorList* p_detectors)
// Handles communication between a control client and the Varex control server.
{
	SocketGuard guard(s);

	string ip = "unknown";
	try {
		ip = get_client_ip(s);
	}
	catch (const std::exception& e) {
		PLOGW << "Could not determine client IP: " << e.what();
	}

	PLOGD << ip << " connected. Waiting for messages.";
	PLOGD << p_detectors->size() << " detectors are available.";

	char recv_buffer[c_recv_buffer_size];
	string pending;

	while (true) {
		int bytes_received = recv(s, recv_buffer, c_recv_buffer_size, 0);
		if (bytes_received <= 0) {
			break;
		}

		pending.append(recv_buffer, static_cast<size_t>(bytes_received));
		if (pending.size() > c_max_pending_size) {
			PLOGW << "Client " << ip << " exceeded max control command buffer; closing connection.";
			break;
		}

		size_t sep = string::npos;
		while ((sep = pending.find(';')) != string::npos) {
			string command = pending.substr(0, sep);
			pending.erase(0, sep + 1);
			if (command.empty()) {
				continue;
			}
			try {
				handle_command(s, p_detectors, command);
			}
			catch (const std::exception& e) {
				PLOGW << "Unable to handle command '" << command << "': " << e.what();
			}
		}
	}

	PLOGD << "Connection closed by client " << ip;
}

void handle_command(SOCKET s, DetectorList* p_detectors, const string& command) {
	vector<string> command_parts = split_command(command);
	int det_index = std::stoi(command_parts.at(1));
	if (det_index < 0 || static_cast<size_t>(det_index) >= p_detectors->size() || !p_detectors->at(static_cast<size_t>(det_index))) {
		throw std::out_of_range("Invalid detector index: " + std::to_string(det_index));
	}

	varex::Detector& detector = *(p_detectors->at(static_cast<size_t>(det_index)));
	string verb = command_parts.at(2);

	if (verb == "set") {
		set_param(s, detector, command_parts);
	}
	else if (verb == "get") {
		get_param(s, detector, command_parts);
	}
	else if (verb == "start_acquisition") {
		detector.start_acquisition();
	}
	else if (verb == "stop_acquisition") {
		detector.stop_acquisition();
	}
	else if (verb == "restart_acquisition") {
		detector.restart_acquisition();
	}
	else {
		PLOGW << "Unable to understand command: " << command;
	}
}

void set_param(SOCKET /*s*/, varex::Detector& detector, const vector<string>& command_parts) {
	string parameter = command_parts.at(3);
	if (parameter == "gain") {
		int value = std::stoi(command_parts.at(4));
		if (value < 0) {
			throw std::invalid_argument("Gain must be non-negative");
		}
		detector.set_gain(static_cast<uint32_t>(value));
	}
	else if (parameter == "exposure_time") {
		double value = std::stod(command_parts.at(4));
		if (!std::isfinite(value) || value < 0.0 || value > 4294967.0) {
			throw std::invalid_argument("Exposure time out of valid range [0, 4294967] ms");
		}
		detector.set_exposure_time(static_cast<uint32_t>(std::llround(value)));
	}
	else if (parameter == "trigger_mode") {
		int value = std::stoi(command_parts.at(4));
		if (value) {
			detector.enable_external_trigger();
		}
		else {
			detector.enable_internal_trigger();
		}
	}
	else if (parameter == "streaming_target") {
		detector.set_streaming_target(command_parts.at(4), command_parts.at(5));
	}
	else {
		PLOGW << "Unknown set parameter: " << parameter;
	}
}

void get_param(SOCKET s, varex::Detector& detector, const vector<string>& command_parts) {
	string parameter = command_parts.at(3);
	if (parameter == "status") {
		char status = static_cast<char>(detector.get_status());
		send_all(s, &status, sizeof(status));
	}
	else if (parameter == "gain") {
		char gain = static_cast<char>(detector.get_gain());
		PLOGD << "Gain requested.";
		send_all(s, &gain, sizeof(gain));
	}
	else if (parameter == "exposure_time") {
		int32_t exposure_time = static_cast<int32_t>(detector.get_exposure_time());
		PLOGD << "Exposure time requested.";
		send_all(s, reinterpret_cast<const char*>(&exposure_time), sizeof(exposure_time));
	}
	else if (parameter == "trigger_mode") {
		char trigger_mode = static_cast<char>(detector.get_trigger_mode());
		PLOGD << "Trigger mode requested.";
		send_all(s, &trigger_mode, sizeof(trigger_mode));
	}
	else {
		PLOGW << "Unknown get parameter: " << parameter;
	}
}

vector<string> split_command(const string& command) {
	return split(command, ':');
}

vector<string> split(const string& str, char delimiter)
{
	vector<string> tokens;
	string token;
	std::istringstream tokenStream(str);
	while (std::getline(tokenStream, token, delimiter))
	{
		tokens.push_back(token);
	}
	return tokens;
}

void send_success(SOCKET s) {
	send_all(s, "1", 1);
}

void send_failed(SOCKET s) {
	send_all(s, "0", 1);
}
