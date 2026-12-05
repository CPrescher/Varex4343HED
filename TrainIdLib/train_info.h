#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>

namespace TrainUSB {
	struct TrainInfo {
		std::string id;
		std::string beam_mode;
		std::string crc;
	};

	bool read_train_info(HANDLE hPort, TrainInfo& out_info);
	std::ostream& operator<<(std::ostream& os, const TrainInfo& train_info);

	bool try_hex2int(const std::string& hex, int64_t& out_value);
	__int64 hex2int(const std::string& hex);

	void start_update_train_info_thread(const std::wstring& port = L"COM3");
	void stop_update_train_info_thread();

	TrainInfo get_train_info();
	__int64 get_current_train_id();
}
