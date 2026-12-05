#pragma once

#include "server.h"
#include "varex.h"
#include <memory>
#include <string>
#include <vector>

using DetectorList = std::vector<std::unique_ptr<varex::Detector>>;

void handle_connection(SOCKET s, DetectorList* p_detectors);

void handle_command(SOCKET s, DetectorList* p_detectors, const std::string& command);
void set_param(SOCKET s, varex::Detector& detector, const std::vector<std::string>& command_parts);
void get_param(SOCKET s, varex::Detector& detector, const std::vector<std::string>& command_parts);

std::vector<std::string> split_command(const std::string& command);
std::vector<std::string> split(const std::string& str, char delimiter);

void send_success(SOCKET s);
void send_failed(SOCKET s);
