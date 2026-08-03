#include <cstdio>

#include "app.h"
#include "config.h"

int main(int argc, char** argv) {
    xzcli::Config config;
    if (!xzcli::LoadConfig(argc, argv, config)) {
        return 1;
    }
    if (config.client_id.empty()) {
        config.client_id = "00000000-0000-0000-0000-000000000000";
    }
    xzcli::App app(config);
    return app.Run();
}
