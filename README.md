# ShortLink

基于 **C++17** 的短链接服务。Nginx 统一入口、Redis 存储与发号，Docker Compose 三服务一键部署。

输入长链接 → 得到短码 → 访问短码 302 跳转到原地址。

---

## 架构

三个服务的职责边界：

| 服务 | 职责 | 对外暴露 |
|---|---|---|
| `nginx` | 唯一入口，反向代理、静态资源、路由分发 | `ports: 80:80` |
| `app` | 业务逻辑，短码生成与跳转 | `expose: 8080`（仅容器网络内） |
| `redis` | 数据存储与原子发号 | 仅容器网络内 |

`app` 使用 `expose` 而非 `ports`，宿主机的 8080 端口不对外开放，所有流量必须经过 Nginx。这样做的目的是把限流、日志、TLS 终止这类横切关注点收敛到网关层。

---

## 性能

**测试环境**：WSL2 Ubuntu 22.04，16 逻辑核，Docker 容器部署，`wrk -t4 -c100 -d20s`

| 路径 | 优化前 | 优化后 | 提升 |
|---|---|---|---|
| 经 Nginx（端到端） | 4505 QPS | **13694 QPS** | **3.0×** |
| 直连 app（应用层） | 6458 QPS | **34136 QPS** | **5.3×** |
| 平均延迟（直连） | 112 ms | **28 ms** | −75% |

### 优化过程

1. **发现异常**：压测时 CPU 占用仅 22%，但 QPS 在 4500 附近不再增长，延迟随并发线性上升——这是典型的排队特征，不是算力瓶颈。
2. **对照实验**：临时为 app 增加宿主机端口映射，绕过 Nginx 直压应用层，QPS 升至 6458，确认 Nginx 约占 30% 吞吐成本，剩余瓶颈在应用内部。
3. **定位根因**：`RedisClient` 使用单一 `redisContext` 并加全局互斥锁，多个请求处理线程在临界区上串行等待，实际并发度退化为 1。
4. **优化**：改为每工作线程持有独立连接（`thread_local`），彻底消除锁竞争。应用层 QPS 提升 5.3 倍。
5. **二次观察**：优化后瓶颈由应用层迁移至 Nginx 转发层（占端到端吞吐的 60%），继续优化应用层收益已很低，故停止在该方向投入。

---

## 快速开始

```bash
git clone https://github.com/realiea/shortlink.git
cd shortlink
docker compose up -d
```

浏览器访问 <http://localhost> 即可使用。首次构建约 3–4 分钟（需下载编译依赖并编译）。

停止与清理：

```bash
docker compose down          # 停止
docker compose down -v       # 停止并删除 Redis 数据卷
```

---

## API

### 创建短链

```http
POST /api/links
Content-Type: application/json

{"url": "https://www.example.com/very/long/path"}
```

响应：

```json
{"code": "1", "short_url": "http://localhost/1"}
```

### 跳转

```http
GET /{code}
```

- 存在 → `302 Found` + `Location: <原始 URL>`
- 不存在 → `404 Not Found`

### 健康检查

```http
GET /health
```

---

## 设计取舍

**短码为什么用 302 而不是 301**
301 是永久重定向，浏览器会缓存结果、后续不再请求服务端，导致访问量无法统计、目标地址无法修改。短链接服务需要统计与可变更，因此使用 302。

**短码为什么用 `INCR` + base62**
`INCR` 是 Redis 的原子操作，多实例并发下不会产生重复 ID；base62（`0-9a-zA-Z`）编码后 6 位即可表示 620 亿量级。相比 UUID，它更短、有序、且无碰撞风险。

**为什么采用多阶段构建**
编译阶段需要 `build-essential`、`cmake`、头文件，体积 1GB 以上；运行阶段只需 `libhiredis`。多阶段构建将编译器排除在最终镜像之外，镜像体积由 1GB+ 降至 **30.5MB**，同时减少了线上攻击面。

**为什么依赖 `healthcheck` 而不是单纯 `depends_on`**
`depends_on` 只保证容器已启动，不保证服务已就绪。Redis 从启动到能响应 `PING` 有数百毫秒延迟，`condition: service_healthy` 才能避免应用抢跑连接失败。

**为什么数据库连接用 `thread_local`**
`cpp-httplib` 以多线程处理请求，而 `hiredis` 的单个 `redisContext` 不是线程安全的。最初用全局锁保证安全，但压测暴露出严重的锁竞争；改为每线程独享连接后，锁完全消除。生产环境应进一步替换为带上限、空闲回收与健康检查的连接池。

---

## 目录结构

```
.
├── CMakeLists.txt          # 构建配置
├── Dockerfile              # 多阶段构建：编译环境与运行环境分离
├── docker-compose.yml      # 三服务编排
├── .dockerignore
├── nginx/
│   └── default.conf        # 反向代理与静态资源路由
├── src/
│   ├── main.cpp            # HTTP 路由与业务逻辑
│   └── redis_client.h      # Redis 客户端（每线程独立连接）
├── web/
│   └── index.html          # 短链生成页面
└── third_party/
    └── httplib.h           # cpp-httplib（header-only）
```

---

## 已知限制

以下都是明确意识到、但当前版本未处理的问题：

- **单点 Redis**：没有主从或哨兵，Redis 不可用时服务直接返回错误，缺少降级与熔断。
- **无持久化数据库**：Redis 同时承担存储与缓存，尚未引入 MySQL/PostgreSQL 作为持久层，因此缓存穿透、击穿、雪崩等问题在现有架构下尚不构成讨论前提。
- **无鉴权与防刷**：任何人均可创建短链，缺少频率限制与黑名单。
- **HTTP 层依赖第三方库**：网络层由 `cpp-httplib` 提供，未自行实现基于 epoll 的事件驱动模型，因此长连接承载能力受限于线程池规模。
- **单机部署**：未验证多实例水平扩展与一致性。

## 后续方向

按优先级排序：引入 Redis 连接池进一步压榨应用层 → 增加令牌桶限流 → 引入 MySQL 作为持久层构建真实的缓存架构 → 以 epoll + 线程池替换 `cpp-httplib` 自实现网络层。
