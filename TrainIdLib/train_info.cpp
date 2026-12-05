#include "train_info.h"
#include "com.h"
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace TrainUSB {
	namespace {
		std::atomic<int64_t> g_current_train_id(0);
		std::mutex g_train_info_mutex;
		TrainInfo g_train_info;

		std::atomic<bool> g_running(false);
		std::mutex g_lifecycle_mutex;
		std::thread g_worker;

		bool parse_and_validate_payload(std::string payload, TrainInfo& out_info, int64_t& out_id) {
			while (!payload.empty() && (payload.back() == '\r' || payload.back() == '\n')) {
				payload.pop_back();
			}
			if (payload.size() != 26) {
				return false;
			}
			for (size_t i = 0; i < 26; ++i) {
				if (!std::isxdigit(static_cast<unsigned char>(payload[i]))) {
					return false;
				}
			}
			std::string id_str = payload.substr(0, 16);
			if (!try_hex2int(id_str, out_id) || out_id <= 0) {
				return false;
			}
			out_info.id = id_str;
			out_info.beam_mode = payload.substr(16, 8);
			out_info.crc = payload.substr(24, 2);
			return true;
		}

		void update_train_info_loop(std::wstring port) {
			HANDLE hPort = INVALID_HANDLE_VALUE;
			int64_t last_accepted_id = 0;
			int64_t pending_candidate_id = 0;
			int consecutive_errors = 0;

			auto handle_serial_error = [&](const char* phase) {
				++consecutive_errors;
				DWORD errors = 0;
				if (!ClearCommError(hPort, &errors, NULL) || consecutive_errors >= 5) {
					std::cerr << "TrainUSB: serial read error while " << phase
						<< " (consecutive=" << consecutive_errors << "), reopening port..." << std::endl;
					close_port(hPort);
					hPort = INVALID_HANDLE_VALUE;
					consecutive_errors = 0;
					Sleep(500);
				}
				else {
					Sleep(50);
				}
			};

			while (g_running.load(std::memory_order_acquire)) {
				if (hPort == INVALID_HANDLE_VALUE) {
					hPort = open_port(port.c_str());
					if (hPort == INVALID_HANDLE_VALUE) {
						std::cerr << "TrainUSB: failed to open serial port (Win32 error "
							<< GetLastError() << "), retrying in 1s..." << std::endl;
						Sleep(1000);
						continue;
					}
					if (!set_dcb(hPort)) {
						std::cerr << "TrainUSB: failed to configure serial port (Win32 error "
							<< GetLastError() << "), retrying in 1s..." << std::endl;
						close_port(hPort);
						hPort = INVALID_HANDLE_VALUE;
						Sleep(1000);
						continue;
					}
					consecutive_errors = 0;
				}

				SerialStatus st = align_to_start(hPort);
				if (st == SerialStatus::Timeout) {
					consecutive_errors = 0;
					continue;
				}
				if (st == SerialStatus::Error) {
					handle_serial_error("aligning");
					continue;
				}

				std::string payload;
				st = read_until_etx(hPort, payload, 64);
				if (st == SerialStatus::Timeout) {
					consecutive_errors = 0;
					continue;
				}
				if (st == SerialStatus::Error) {
					handle_serial_error("reading frame");
					continue;
				}

				consecutive_errors = 0;

				TrainInfo parsed;
				int64_t parsed_id = 0;
				if (!parse_and_validate_payload(payload, parsed, parsed_id)) {
					continue;
				}

				// Glitch filter: prevent a single corrupted serial packet (e.g. 1-bit flip)
				// from jumping g_current_train_id forward and poisoning downstream monotonic ratchets.
				bool accept = false;
				if (last_accepted_id == 0) {
					// Initial lock: require two consecutive consistent packets
					if (pending_candidate_id > 0 && parsed_id >= pending_candidate_id && parsed_id <= pending_candidate_id + 5) {
						accept = true;
						pending_candidate_id = 0;
					}
					else {
						pending_candidate_id = parsed_id;
					}
				}
				else if (parsed_id >= last_accepted_id && parsed_id <= last_accepted_id + 20) {
					// Normal continuous 10 Hz progression (or brief <=2s gap)
					accept = true;
					pending_candidate_id = 0;
				}
				else {
					// Large jump or backwards discontinuity: require confirmation by the next packet
					if (pending_candidate_id > 0 && parsed_id >= pending_candidate_id && parsed_id <= pending_candidate_id + 5) {
						accept = true;
						pending_candidate_id = 0;
					}
					else {
						pending_candidate_id = parsed_id;
					}
				}

				if (!accept) {
					continue;
				}

				last_accepted_id = parsed_id;
				g_current_train_id.store(parsed_id, std::memory_order_release);
				{
					std::lock_guard<std::mutex> lock(g_train_info_mutex);
					g_train_info = parsed;
				}
			}

			close_port(hPort);
		}
	}

	bool read_train_info(HANDLE hPort, TrainInfo& out_info) {
		std::string payload;
		if (read_until_etx(hPort, payload, 64) != SerialStatus::Ok) {
			return false;
		}
		int64_t parsed_id = 0;
		return parse_and_validate_payload(payload, out_info, parsed_id);
	}

	std::ostream& operator<<(std::ostream& os, const TrainInfo& info) {
		__int64 train_id_num = hex2int(info.id);
		os << "Train: " << train_id_num << " "
		   << "Beam Mode: " << info.beam_mode << " "
		   << "CRC: " << info.crc;
		return os;
	}

	bool try_hex2int(const std::string& hex, int64_t& out_value) {
		if (hex.empty()) {
			return false;
		}
		for (size_t i = 0; i < hex.size(); ++i) {
			if (!std::isxdigit(static_cast<unsigned char>(hex[i]))) {
				return false;
			}
		}
		char* endptr = nullptr;
		errno = 0;
		unsigned long long val = std::strtoull(hex.c_str(), &endptr, 16);
		if (errno != 0 || endptr != hex.c_str() + hex.size()) {
			return false;
		}
		if (val > static_cast<unsigned long long>(INT64_MAX)) {
			return false;
		}
		out_value = static_cast<int64_t>(val);
		return true;
	}

	__int64 hex2int(const std::string& hex) {
		int64_t value = 0;
		if (!try_hex2int(hex, value)) {
			return 0;
		}
		return static_cast<__int64>(value);
	}

	void start_update_train_info_thread(const std::wstring& port) {
		std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
		if (!g_running.load(std::memory_order_acquire)) {
			g_running.store(true, std::memory_order_release);
			g_worker = std::thread(update_train_info_loop, port);
		}
	}

	void stop_update_train_info_thread() {
		std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
		if (g_running.exchange(false, std::memory_order_acq_rel)) {
			if (g_worker.joinable()) {
				g_worker.join();
			}
		}
	}

	TrainInfo get_train_info() {
		std::lock_guard<std::mutex> lock(g_train_info_mutex);
		return g_train_info;
	}

	__int64 get_current_train_id() {
		return static_cast<__int64>(g_current_train_id.load(std::memory_order_acquire));
	}
}
