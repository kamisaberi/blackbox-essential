#include "blackbox/af_xdp_engine.hpp"
#include <iostream>
#include <fstream>
#include <sstream>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <cstdint>
#include <limits>
#include <mutex>
#include <vector>
#include <unistd.h>
#include <poll.h>
#include <net/if.h>
#include <sys/mman.h>
#include <linux/if_link.h>
#include <linux/if_xdp.h>

#if __has_include(<xdp/xsk.h>)
#include <xdp/xsk.h>
#elif __has_include(<bpf/xsk.h>)
#include <bpf/xsk.h>
#endif

namespace blackbox::ingest
{
    namespace
    {
        bool extract_json_string(const std::string &doc, const std::string &key, std::string &out)
        {
            const std::string needle = "\"" + key + "\"";
            size_t pos = doc.find(needle);
            if (pos == std::string::npos)
                return false;
            pos = doc.find(':', pos + needle.size());
            if (pos == std::string::npos)
                return false;
            size_t first_q = doc.find('"', pos + 1);
            if (first_q == std::string::npos)
                return false;
            size_t second_q = doc.find('"', first_q + 1);
            if (second_q == std::string::npos)
                return false;
            out = doc.substr(first_q + 1, second_q - first_q - 1);
            return true;
        }

        bool extract_json_uint_array(const std::string &doc, const std::string &key, std::vector<uint32_t> &out)
        {
            const std::string needle = "\"" + key + "\"";
            size_t pos = doc.find(needle);
            if (pos == std::string::npos)
                return false;
            pos = doc.find(':', pos + needle.size());
            if (pos == std::string::npos)
                return false;
            size_t open_b = doc.find('[', pos + 1);
            size_t close_b = (open_b != std::string::npos) ? doc.find(']', open_b + 1) : std::string::npos;
            if (open_b == std::string::npos || close_b == std::string::npos)
                return false;

            std::string body = doc.substr(open_b + 1, close_b - open_b - 1);
            std::string cur;
            out.clear();
            for (char c : body)
            {
                if (std::isdigit(static_cast<unsigned char>(c)))
                {
                    cur.push_back(c);
                }
                else if (!cur.empty())
                {
                    try { out.push_back(static_cast<uint32_t>(std::stoul(cur))); } catch (...) {}
                    cur.clear();
                }
            }
            if (!cur.empty())
            {
                try { out.push_back(static_cast<uint32_t>(std::stoul(cur))); } catch (...) {}
            }
            return !out.empty();
        }

        bool extract_json_uint(const std::string &doc, const std::string &key, uint32_t &out)
        {
            const std::string needle = "\"" + key + "\"";
            size_t pos = doc.find(needle);
            if (pos == std::string::npos)
                return false;
            pos = doc.find(':', pos + needle.size());
            if (pos == std::string::npos)
                return false;
            size_t p = pos + 1;
            while (p < doc.size() && std::isspace(static_cast<unsigned char>(doc[p])))
                ++p;
            std::string num;
            while (p < doc.size() && std::isdigit(static_cast<unsigned char>(doc[p])))
                num.push_back(doc[p++]);
            if (num.empty())
                return false;
            try { out = static_cast<uint32_t>(std::stoul(num)); return true; } catch (...) { return false; }
        }

        bool extract_json_bool(const std::string &doc, const std::string &key, bool &out)
        {
            const std::string needle = "\"" + key + "\"";
            size_t pos = doc.find(needle);
            if (pos == std::string::npos)
                return false;
            pos = doc.find(':', pos + needle.size());
            if (pos == std::string::npos)
                return false;
            size_t p = pos + 1;
            while (p < doc.size() && std::isspace(static_cast<unsigned char>(doc[p])))
                ++p;
            if (doc.compare(p, 4, "true") == 0) { out = true; return true; }
            if (doc.compare(p, 5, "false") == 0) { out = false; return true; }
            return false;
        }
    } // namespace

    AfXdpConfig AfXdpConfig::load_from_json(const std::string &json_path)
    {
        AfXdpConfig cfg{};

        std::vector<std::string> search_paths = {
            json_path,
            "configs/af_xdp_config.json",
            "../configs/af_xdp_config.json",
            "blackbox-essential/configs/af_xdp_config.json",
            "/etc/sentinel/af_xdp_config.json"};

        std::ifstream file;
        std::string resolved_path;
        for (const auto &path : search_paths)
        {
            if (path.empty())
                continue;
            file.open(path);
            if (file.is_open())
            {
                resolved_path = path;
                break;
            }
            file.clear();
        }

        if (!file.is_open())
        {
            std::cout << "[!] [AF_XDP Config] Config file not found at " << json_path
                      << ". Using VMware default fallback settings (ens160, Q0, XDP_COPY)." << std::endl;
            return cfg;
        }

        std::ostringstream buf;
        buf << file.rdbuf();
        const std::string doc = buf.str();

        extract_json_string(doc, "interface_name", cfg.interface_name);

        std::vector<uint32_t> parsed_queues;
        if (extract_json_uint_array(doc, "queue_ids", parsed_queues))
        {
            cfg.queue_ids = std::move(parsed_queues);
        }
        else
        {
            uint32_t single_q = 0;
            if (extract_json_uint(doc, "queue_id", single_q))
                cfg.queue_ids = {single_q};
        }

        uint32_t tmp = 0;
        if (extract_json_uint(doc, "frame_size", tmp) && tmp >= 256)
            cfg.frame_size = tmp;

        if ((extract_json_uint(doc, "frame_count", tmp) || extract_json_uint(doc, "num_frames", tmp)) && tmp >= 2)
            cfg.num_frames = tmp;

        bool flag = cfg.force_copy_mode;
        if (extract_json_bool(doc, "vmware_skb_fallback", flag) ||
            extract_json_bool(doc, "force_copy_mode", flag))
        {
            cfg.force_copy_mode = flag;
        }

        if (cfg.queue_ids.empty())
            cfg.queue_ids.push_back(0);
        cfg.queue_id = cfg.queue_ids[0];

        std::cout << "[+] [AF_XDP Config] Loaded dynamic config from " << resolved_path
                  << ": Interface=" << cfg.interface_name
                  << " | Queues=" << cfg.queue_ids.size()
                  << " | FrameSize=" << cfg.frame_size
                  << " | ForceCopy=" << (cfg.force_copy_mode ? "true" : "false") << std::endl;

        return cfg;
    }

    struct UmemContext
    {
        struct xsk_ring_prod fq{};
        struct xsk_ring_cons cq{};
        struct xsk_umem *umem{nullptr};
        void *buffer{nullptr};
        std::mutex fq_mutex;
        std::vector<uint64_t> pending_free_frames;
    };

    struct SocketContext
    {
        struct xsk_ring_cons rx{};
        struct xsk_ring_prod tx{};
        struct xsk_socket *xsk{nullptr};
        int fd{-1};
        uint32_t queue_id{0};
    };

    AfXdpEngine::AfXdpEngine(AfXdpConfig config)
        : config_(std::move(config))
    {
        if (config_.queue_ids.empty())
            config_.queue_ids.push_back(config_.queue_id);
    }

    AfXdpEngine::~AfXdpEngine()
    {
        stop();
    }

    bool AfXdpEngine::allocate_umem()
    {
        if (config_.frame_size < 256 || config_.num_frames < 2)
        {
            std::cerr << "[-] [AF_XDP] Invalid UMEM geometry (frame_size=" << config_.frame_size
                      << ", num_frames=" << config_.num_frames << ")" << std::endl;
            return false;
        }

        const size_t nframes = static_cast<size_t>(config_.num_frames);
        const size_t fsize = static_cast<size_t>(config_.frame_size);
        if (nframes > std::numeric_limits<size_t>::max() / fsize)
        {
            std::cerr << "[-] [AF_XDP] UMEM size overflow detected." << std::endl;
            return false;
        }

        umem_size_ = nframes * fsize;

        if (posix_memalign(&umem_buffer_, static_cast<size_t>(getpagesize()), umem_size_) != 0)
        {
            std::cerr << "[-] [AF_XDP] Failed to allocate page-aligned UMEM memory ("
                      << umem_size_ << " bytes)" << std::endl;
            umem_buffer_ = nullptr;
            umem_size_ = 0;
            return false;
        }

        umem_info_ = std::make_unique<UmemContext>();
        umem_info_->buffer = umem_buffer_;

        struct xsk_umem_config u_cfg{};
        u_cfg.fill_size = config_.num_frames;
        u_cfg.comp_size = config_.num_frames / 2;
        u_cfg.frame_size = config_.frame_size;
        u_cfg.frame_headroom = 0;
        u_cfg.flags = 0;

        int ret = xsk_umem__create(&umem_info_->umem,
                                   umem_buffer_,
                                   umem_size_,
                                   &umem_info_->fq,
                                   &umem_info_->cq,
                                   &u_cfg);
        if (ret != 0)
        {
            std::cerr << "[-] [AF_XDP] xsk_umem__create failed: " << strerror(-ret) << std::endl;
            umem_info_.reset();
            free(umem_buffer_);
            umem_buffer_ = nullptr;
            umem_size_ = 0;
            return false;
        }

        const uint32_t initial_fill = config_.num_frames / 2;
        uint32_t idx = 0;
        uint32_t reserved = xsk_ring_prod__reserve(&umem_info_->fq, initial_fill, &idx);
        if (reserved > 0)
        {
            for (uint32_t i = 0; i < reserved; ++i)
            {
                *xsk_ring_prod__fill_addr(&umem_info_->fq, idx++) =
                    static_cast<uint64_t>(i) * static_cast<uint64_t>(config_.frame_size);
            }
            xsk_ring_prod__submit(&umem_info_->fq, reserved);
        }

        for (uint32_t i = reserved; i < config_.num_frames; ++i)
        {
            umem_info_->pending_free_frames.push_back(
                static_cast<uint64_t>(i) * static_cast<uint64_t>(config_.frame_size));
        }

        return true;
    }

    bool AfXdpEngine::setup_xsk_socket(size_t socket_idx, uint32_t q_id, bool attempt_zero_copy)
    {
        auto sock_ctx = std::make_unique<SocketContext>();
        sock_ctx->queue_id = q_id;

        struct xsk_socket_config x_cfg{};
        x_cfg.rx_size = XSK_RING_CONS__DEFAULT_NUM_DESCS;
        x_cfg.tx_size = XSK_RING_PROD__DEFAULT_NUM_DESCS;
        x_cfg.libbpf_flags = XSK_LIBBPF_FLAGS__INHIBIT_PROG_LOAD;

        if (attempt_zero_copy)
        {
            x_cfg.bind_flags = XDP_ZEROCOPY;
            x_cfg.xdp_flags = XDP_FLAGS_DRV_MODE;
        }
        else
        {
            x_cfg.bind_flags = XDP_COPY;
            x_cfg.xdp_flags = XDP_FLAGS_SKB_MODE;
        }

        int ret = xsk_socket__create(&sock_ctx->xsk,
                                     config_.interface_name.c_str(),
                                     q_id,
                                     umem_info_->umem,
                                     &sock_ctx->rx,
                                     &sock_ctx->tx,
                                     &x_cfg);
        if (ret != 0)
            return false;

        sock_ctx->fd = xsk_socket__fd(sock_ctx->xsk);

        if (socket_idx < xsk_sockets_.size())
            xsk_sockets_[socket_idx] = std::move(sock_ctx);
        else
            xsk_sockets_.push_back(std::move(sock_ctx));

        return true;
    }

    bool AfXdpEngine::start()
    {
        if (running_.load())
            return true;

        if (!allocate_umem())
            return false;

        xsk_sockets_.clear();
        bool all_zero_copy = !config_.force_copy_mode && !config_.queue_ids.empty();

        for (size_t idx = 0; idx < config_.queue_ids.size(); ++idx)
        {
            uint32_t q_id = config_.queue_ids[idx];
            bool bound = false;

            if (!config_.force_copy_mode)
                bound = setup_xsk_socket(idx, q_id, true);

            if (!bound)
            {
                all_zero_copy = false;
                bound = setup_xsk_socket(idx, q_id, false);
                if (!bound)
                {
                    std::cerr << "[-] [AF_XDP Engine] Failed to bind AF_XDP socket on "
                              << config_.interface_name << " (Queue " << q_id << ")" << std::endl;
                    stop();
                    return false;
                }
            }
        }

        zero_copy_active_ = all_zero_copy;

        if (zero_copy_active_)
        {
            std::cout << "\033[1;32m[+] [AF_XDP Engine] Multi-Queue RSS bound across "
                      << xsk_sockets_.size() << " queue(s) in HARDWARE ZERO-COPY mode (40M+ EPS capacity)\033[0m" << std::endl;
        }
        else
        {
            std::cout << "\033[1;33m[!] [AF_XDP Engine] Multi-Queue RSS bound across "
                      << xsk_sockets_.size() << " queue(s) in XDP_COPY mode (VMware/Docker fallback)\033[0m" << std::endl;
        }

        running_.store(true);
        return true;
    }

    void AfXdpEngine::stop()
    {
        running_.store(false);

        for (auto &sock_ctx : xsk_sockets_)
        {
            if (sock_ctx && sock_ctx->xsk)
            {
                xsk_socket__delete(sock_ctx->xsk);
                sock_ctx->xsk = nullptr;
                sock_ctx->fd = -1;
            }
        }
        xsk_sockets_.clear();

        if (umem_info_)
        {
            if (umem_info_->umem)
            {
                xsk_umem__delete(umem_info_->umem);
                umem_info_->umem = nullptr;
            }
            umem_info_->pending_free_frames.clear();
            umem_info_.reset();
        }
        if (umem_buffer_)
        {
            free(umem_buffer_);
            umem_buffer_ = nullptr;
        }
        umem_size_ = 0;
        zero_copy_active_ = false;
    }

    uint32_t AfXdpEngine::poll_queue(size_t queue_idx, uint32_t max_batch, PacketHandler handler)
    {
        if (!running_.load() || !umem_info_ || !umem_buffer_ ||
            queue_idx >= xsk_sockets_.size() || !xsk_sockets_[queue_idx])
            return 0;

        auto &sock_ctx = xsk_sockets_[queue_idx];
        uint32_t idx_rx = 0;
        uint32_t rcvd = xsk_ring_cons__peek(&sock_ctx->rx, max_batch, &idx_rx);
        if (rcvd == 0)
            return 0;

        // Zero-heap fast path for typical batches up to 64 descriptors
        uint64_t stack_addrs[64];
        std::vector<uint64_t> heap_addrs;
        uint64_t *recycled = stack_addrs;
        if (rcvd > 64)
        {
            heap_addrs.resize(rcvd);
            recycled = heap_addrs.data();
        }

        uint32_t recycled_count = 0;
        const uint64_t fsize = static_cast<uint64_t>(config_.frame_size);

        for (uint32_t i = 0; i < rcvd; ++i)
        {
            const struct xdp_desc *desc = xsk_ring_cons__rx_desc(&sock_ctx->rx, idx_rx++);
            uint64_t addr = desc->addr;
            uint32_t len = desc->len;

            if (addr <= umem_size_ && static_cast<size_t>(len) <= umem_size_ - static_cast<size_t>(addr))
            {
                if (handler)
                {
                    const uint8_t *pkt_ptr = static_cast<const uint8_t *>(umem_buffer_) + addr;
                    handler(pkt_ptr, len);
                }
            }

            if (fsize > 0 && addr < umem_size_)
            {
                recycled[recycled_count++] = (addr / fsize) * fsize;
            }
        }

        xsk_ring_cons__release(&sock_ctx->rx, rcvd);
        total_packets_.fetch_add(rcvd, std::memory_order_relaxed);

        // Return the exact received frame addresses (never fabricate 0..rcvd-1)
        std::lock_guard<std::mutex> lock(umem_info_->fq_mutex);
        for (uint32_t i = 0; i < recycled_count; ++i)
        {
            umem_info_->pending_free_frames.push_back(recycled[i]);
        }

        if (!umem_info_->pending_free_frames.empty())
        {
            uint32_t want = static_cast<uint32_t>(umem_info_->pending_free_frames.size());
            if (want > max_batch)
                want = max_batch;

            uint32_t idx_fq = 0;
            uint32_t reserved = xsk_ring_prod__reserve(&umem_info_->fq, want, &idx_fq);
            for (uint32_t i = 0; i < reserved; ++i)
            {
                *xsk_ring_prod__fill_addr(&umem_info_->fq, idx_fq++) =
                    umem_info_->pending_free_frames.back();
                umem_info_->pending_free_frames.pop_back();
            }
            if (reserved > 0)
            {
                xsk_ring_prod__submit(&umem_info_->fq, reserved);
            }
        }

        return rcvd;
    }

    uint32_t AfXdpEngine::poll_batch(uint32_t max_batch, PacketHandler handler)
    {
        return poll_queue(0, max_batch, handler);
    }

    uint32_t AfXdpEngine::poll_all_queues(uint32_t max_batch_per_queue, PacketHandler handler)
    {
        uint32_t total_rcvd = 0;
        for (size_t q_idx = 0; q_idx < xsk_sockets_.size(); ++q_idx)
            total_rcvd += poll_queue(q_idx, max_batch_per_queue, handler);
        return total_rcvd;
    }

    int AfXdpEngine::get_xsk_fd(size_t queue_idx) const
    {
        if (queue_idx < xsk_sockets_.size() && xsk_sockets_[queue_idx])
            return xsk_sockets_[queue_idx]->fd;
        return -1;
    }

} // namespace blackbox::ingest