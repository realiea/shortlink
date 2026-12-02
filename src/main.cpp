#include "httplib.h"
#include "redis_client.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {
const char* kChars =
    "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

std::string encodeBase62(uint64_t n) {
    if (n == 0) return std::string(1, kChars[0]);
    std::string s;
    while (n > 0) {
        s.push_back(kChars[n % 62]);
        n /= 62;
    }
    std::reverse(s.begin(), s.end());
    return s;
}
}  // namespace

int main() {
    const char* envHost = std::getenv("REDIS_HOST");
    RedisClient redis(envHost ? envHost : "127.0.0.1", 6379);

    httplib::Server svr;

    svr.Get("/health", [](const httplib::Request&, httplib::Response& res) {
        res.set_content("{\"status\":\"ok\"}", "application/json");
    });

    svr.Post("/api/links", [&](const httplib::Request& req, httplib::Response& res) {
        auto body = nlohmann::json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.contains("url") || !body["url"].is_string()) {
            res.status = 400;
            res.set_content("{\"error\":\"body must contain url\"}", "application/json");
            return;
        }

        const std::string url = body["url"].get<std::string>();
        long long id = redis.incr("shorturl:seq");
        const std::string code = encodeBase62(static_cast<uint64_t>(id));
        redis.setex("shorturl:url:" + code, url, 86400);

        nlohmann::json out;
        out["code"] = code;
        out["short_url"] = "http://localhost/" + code;
        res.set_content(out.dump(), "application/json");
    });

    svr.Get(R"(/([0-9a-zA-Z]{1,8}))",
            [&](const httplib::Request& req, httplib::Response& res) {
                const std::string code = req.matches[1];
                std::string url = redis.get("shorturl:url:" + code);
                if (url.empty()) {
                    res.status = 404;
                    res.set_content("{\"error\":\"not found\"}", "application/json");
                    return;
                }
                res.set_redirect(url, 302);
            });

    std::cout << "listening on 0.0.0.0:8080" << std::endl;
    svr.listen("0.0.0.0", 8080);
    return 0;
}
