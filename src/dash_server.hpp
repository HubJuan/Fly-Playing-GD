// A tiny local web server so the dashboard can be a normal browser window next to the game.
//  * Only listens on 127.0.0.1 (this computer). Nothing on your network or the internet can reach it.
//  * GET /            the dashboard page
//  * GET /state       what the fly is doing right now (JSON)
//  * POST /cmd?name=x&value=y   buttons and sliders from the dashboard
// The socket code lives in dash_server.cpp so no Windows networking headers leak into the Geode code.
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace fly {

struct Command {
    std::string name, value;
};

class DashServerCore;

class DashServer {
public:
    DashServer();
    ~DashServer();
    DashServer(const DashServer&) = delete;
    DashServer& operator=(const DashServer&) = delete;

    bool start(int port, std::string page);  // page: the dashboard HTML to serve
    void stop();
    void publish(std::string json);          // game thread: newest state
    std::vector<Command> takeCommands();     // game thread: buttons pressed since last time
    void setToast(std::string t);            // game thread: short message for the dashboard
    bool running() const;
    int port() const;

private:
    std::unique_ptr<DashServerCore> core_;
};

}  // namespace fly
