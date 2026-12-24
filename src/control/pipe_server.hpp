#pragma once

#include <functional>
#include <string>

namespace swbfvr::control {

using PipeCommandHandler = std::function<std::string(const std::string&)>;

bool start_pipe_server(PipeCommandHandler handler);
void stop_pipe_server();

}  // namespace swbfvr::control
