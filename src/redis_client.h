#pragma once

#include <hiredis/hiredis.h>

#include <stdexcept>
#include <string>

// 每个工作线程持有自己的 Redis 连接，线程之间无共享状态，
// 因此不需要加锁。生产环境应换成带上限、空闲回收和健康检查的连接池。
class RedisClient {
public:
    RedisClient(std::string host, int port)
        : host_(std::move(host)), port_(port) {}

    RedisClient(const RedisClient&) = delete;
    RedisClient& operator=(const RedisClient&) = delete;

    std::string get(const std::string& key) {
        auto* reply = static_cast<redisReply*>(
            redisCommand(conn(), "GET %s", key.c_str()));
        if (reply == nullptr) throw std::runtime_error("redis GET failed");
        std::string result;
        if (reply->type == REDIS_REPLY_STRING) {
            result.assign(reply->str, reply->len);
        }
        freeReplyObject(reply);
        return result;
    }

    void setex(const std::string& key, const std::string& value, int ttlSeconds) {
        auto* reply = static_cast<redisReply*>(
            redisCommand(conn(), "SET %s %s EX %d",
                         key.c_str(), value.c_str(), ttlSeconds));
        if (reply == nullptr) throw std::runtime_error("redis SET failed");
        freeReplyObject(reply);
    }

    long long incr(const std::string& key) {
        auto* reply = static_cast<redisReply*>(
            redisCommand(conn(), "INCR %s", key.c_str()));
        if (reply == nullptr || reply->type != REDIS_REPLY_INTEGER) {
            if (reply) freeReplyObject(reply);
            throw std::runtime_error("redis INCR failed");
        }
        long long v = reply->integer;
        freeReplyObject(reply);
        return v;
    }

private:
    redisContext* conn() const {
        static thread_local redisContext* c = nullptr;
        if (c != nullptr && c->err) {
            redisFree(c);
            c = nullptr;
        }
        if (c == nullptr) {
            c = redisConnect(host_.c_str(), port_);
            if (c == nullptr || c->err) {
                std::string msg = c ? c->errstr : "alloc failed";
                if (c) { redisFree(c); c = nullptr; }
                throw std::runtime_error("redis connect failed: " + msg);
            }
        }
        return c;
    }

    std::string host_;
    int port_;
};
