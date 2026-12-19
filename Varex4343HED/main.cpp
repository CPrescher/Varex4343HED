#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <plog/Log.h>
#include <plog/Appenders/ConsoleAppender.h>
#include "server.h"
#include "handle.h"
#include "varex.h"
#include "train_info.h"

namespace {
	// Independent of callbacks, blocking control commands and stream senders.
	class HealthMonitor {
		std::atomic<bool> stop_{false};
		std::thread worker_;
	public:
		explicit HealthMonitor(const DetectorList& detectors)
			: worker_([this, &detectors] {
				while (!stop_) {
					std::this_thread::sleep_for(std::chrono::seconds(5));
					for (const auto& detector : detectors)
						detector->log_health();
				}
			}) {}

		~HealthMonitor() {
			stop_ = true;
			worker_.join();
		}
	};

	void print_usage(const char* prog) {
		std::cout
			<< "Usage: " << prog << " [options]\n"
			<< "Options:\n"
			<< "  --port <port>           Control server TCP port (default: 3490)\n"
			<< "  --com <COMx>            Train ID serial port (default: COM3)\n"
			<< "  --target <ip:port>      Optional initial streaming target (repeatable for Det 0, Det 1, ...)\n"
			<< "                          (useful if Karabo is already running and not restarted)\n"
			<< "  --reconnect-per-frame   Close and reconnect streaming TCP socket on every frame\n"
			<< "                          (default: persistent TCP connection, reconnect only on error)\n"
			<< "  --log-level <level>     Log level: debug, info, warn (default: info)\n"
			<< "  -h, --help              Show this help message\n";
	}
}

int main(int argc, char* argv[]) {
	std::string control_port = "3490";
	std::string com_port = "COM3";
	std::vector<std::pair<std::string, std::string>> initial_targets;
	bool reconnect_per_frame = false;
	plog::Severity log_level = plog::info;

	for (int i = 1; i < argc; ++i) {
		std::string arg = argv[i];
		if (arg == "-h" || arg == "--help") {
			print_usage(argv[0]);
			return 0;
		}
		else if (arg == "--reconnect-per-frame") {
			reconnect_per_frame = true;
		}
		else if (arg == "--port") {
			if (i + 1 >= argc) {
				std::cerr << "Missing value for --port" << std::endl;
				print_usage(argv[0]);
				return 1;
			}
			control_port = argv[++i];
		}
		else if (arg == "--com") {
			if (i + 1 >= argc) {
				std::cerr << "Missing value for --com" << std::endl;
				print_usage(argv[0]);
				return 1;
			}
			com_port = argv[++i];
		}
		else if (arg == "--target") {
			if (i + 1 >= argc) {
				std::cerr << "Missing value for --target" << std::endl;
				print_usage(argv[0]);
				return 1;
			}
			std::string target = argv[++i];
			size_t colon = target.rfind(':');
			if (colon == std::string::npos || colon == 0 || colon + 1 >= target.size()) {
				std::cerr << "Invalid --target format (expected ip:port): " << target << std::endl;
				return 1;
			}
			initial_targets.push_back(std::make_pair(target.substr(0, colon), target.substr(colon + 1)));
		}
		else if (arg == "--log-level") {
			if (i + 1 >= argc) {
				std::cerr << "Missing value for --log-level" << std::endl;
				print_usage(argv[0]);
				return 1;
			}
			std::string lvl = argv[++i];
			if (lvl == "debug") {
				log_level = plog::debug;
			}
			else if (lvl == "info") {
				log_level = plog::info;
			}
			else if (lvl == "warn" || lvl == "warning") {
				log_level = plog::warning;
			}
			else {
				std::cerr << "Unknown log level: " << lvl << std::endl;
				return 1;
			}
		}
		else {
			std::cerr << "Unknown argument: " << arg << std::endl;
			print_usage(argv[0]);
			return 1;
		}
	}

	// Initialize logging
	static plog::RollingFileAppender<plog::TxtFormatter> fileAppender("varex.log", 10000000, 5);
	static plog::ConsoleAppender<plog::TxtFormatter> consoleAppender;
	plog::init(log_level, &fileAppender).addAppender(&consoleAppender);

	PLOGI << "Starting Varex4343HED server (build=2026-12-19-rc2, port=" << control_port
		<< ", com=" << com_port
		<< ", streaming=" << (reconnect_per_frame ? "reconnect-per-frame" : "persistent") << ")";

	try {
		if (start_WSA() != 0) {
			throw std::runtime_error("WSAStartup failed");
		}

		std::wstring com_port_w(com_port.begin(), com_port.end());
		TrainUSB::start_update_train_info_thread(com_port_w);

		DetectorList detectors = varex::get_detectors(reconnect_per_frame);
		HealthMonitor monitor(detectors);

		for (size_t idx = 0; idx < initial_targets.size() && idx < detectors.size(); ++idx) {
			detectors[idx]->set_streaming_target(initial_targets[idx].first, initial_targets[idx].second);
		}

		SOCKET entry_socket = start_server("0.0.0.0", control_port.c_str());
		PLOGI << "Control server listening on 0.0.0.0:" << control_port;

		while (true) {
			SOCKET client_socket = INVALID_SOCKET;
			try {
				client_socket = accept_client(entry_socket);
				std::thread t(handle_connection, client_socket, &detectors);
				t.detach();
			}
			catch (const std::exception& ex) {
				if (client_socket != INVALID_SOCKET) {
					closesocket(client_socket);
				}
				PLOGW << "Accept/thread error: " << ex.what();
				Sleep(100);
			}
		}
	}
	catch (const std::exception& ex) {
		PLOGE << "Fatal exception: " << ex.what();
		std::cerr << "### Fatal exception occurred! Error: " << ex.what() << std::endl;
		TrainUSB::stop_update_train_info_thread();
		return 1;
	}

	TrainUSB::stop_update_train_info_thread();
	return 0;
}
