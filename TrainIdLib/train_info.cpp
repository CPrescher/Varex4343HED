#include "train_info.h"
#include "com.h"
#include <atomic>
#include <cctype>
#include <cerrno>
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

		void update_train_info_loop(std::wstring port) {
			HANDLE hPort = INVALID_HANDLE_VALUE;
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
				}

				SerialStatus st = align_to_start(hPort);
				if (st == SerialStatus::Timeout) {
					continue;
				}
				if (st == SerialStatus::Error) {
					DWORD errors = 0;
					if (!ClearCommError(hPort, &errors, NULL)) {
						std::cerr << "TrainUSB: serial read error while aligning, reopening port..." << std::endl;
						close_port(hPort);
						hPort = INVALID_HANDLE_VALUE;
						Sleep(500);
					}
					continue;
				}

				std::string payload;
				st = read_until_etx(hPort, payload, 64);
				if (st == SerialStatus::Timeout) {
					continue;
				}
				if (st == SerialStatus::Error) {
					DWORD errors = 0;
					if (!ClearCommError(hPort, &errors, NULL)) {
						std::cerr << "TrainUSB: serial read error while reading frame, reopening port..." << std::endl;
						close_port(hPort);
						hPort = INVALID_HANDLE_VALUE;
						Sleep(500);
					}
					continue;
				}

				if (payload.size() < 26) {
					continue;
				}

				int64_t parsed_id = 0;
				std::string id_str = payload.substr(0, 16);
				if (!try_hex2int(id_str, parsed_id)) {
					continue;
				}

				TrainInfo parsed;
				parsed.id = id_str;
				parsed.beam_mode = payload.substr(16, 8);
				parsed.crc = payload.substr(24, 2);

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
		if (payload.size() < 26) {
			return false;
		}
		for (size_t i = 0; i < 16; ++i) {
			if (!std::isxdigit(static_cast<unsigned char>(payload[i]))) {
				return false;
			}
		}
		out_info.id = payload.substr(0, 16);
		out_info.beam_mode = payload.substr(16, 8);
		out_info.crc = payload.substr(24, 2);
		return true;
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
