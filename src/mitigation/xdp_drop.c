#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_endian.h>
#include <bpf/bpf_core_read.h>

#define ETH_P_IP 0x0800
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define GTPU_PORT 2152
#define GTPU_G_PDU 0xFF
#define GTPU_FLAG_EXT 0x04

// 1. In-Kernel Drop Map (IPv4 -> Hit Counter)
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 65536);
    __type(key, __u32);
    __type(value, __u64);
} blocked_ip_map SEC(".maps");

// 2. AF_XDP Sockets Redirection Map (Rx Queue Index -> XSK Socket FD)
struct {
    __uint(type, BPF_MAP_TYPE_XSKMAP);
    __uint(max_entries, 64);
    __type(key, __u32);
    __type(value, __u32);
} xsks_map SEC(".maps");

// 3. Idea D: Deception Honeynet Target Specification
struct deception_target {
    __u32 decoy_ip;
    __u16 decoy_port;
    __u8  decoy_mac[6];
    __u8  rewrite_mac;
    __u8  pad;
    __u64 hit_counter;
};

// 4. In-Kernel Deception Redirection Map (Attacker IPv4 -> Decoy Target)
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 65536);
    __type(key, __u32);
    __type(value, struct deception_target);
} deception_map SEC(".maps");

// 3GPP TS 29.281 GTP-U Header (8 bytes base)
struct gtpuhdr {
    __u8  flags;
    __u8  msg_type;
    __be16 length;
    __be32 teid;
} __attribute__((packed));

// 3GPP S-NSSAI Slice Policy
struct slice_policy {
    __u32 sst;
    __u32 sd;
    __u32 allowed_inner_ip;
    __u16 allowed_ports[4];
    __u8  isolation_level;
    __u8  pad[3];
    __u64 packet_counter;
    __u64 violation_counter;
};

// 5. TEID -> 3GPP Slice Policy Map (Key: __u32 TEID)
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 65536);
    __type(key, __u32);
    __type(value, struct slice_policy);
} teid_slice_map SEC(".maps");

// 6. Per-Slice Drop & Violation Counters (Key: __u32 SST; 0 = rogue/unmapped TEID)
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 16);
    __type(key, __u32);
    __type(value, __u64);
} slice_drop_map SEC(".maps");

static __always_inline void inc_slice_drop(__u32 key) {
    __u64 *cnt = bpf_map_lookup_elem(&slice_drop_map, &key);
    if (cnt) {
        __sync_fetch_and_add(cnt, 1);
    } else {
        __u64 init_val = 1;
        bpf_map_update_elem(&slice_drop_map, &key, &init_val, BPF_NOEXIST);
    }
}

static __always_inline __u16 csum_fold_helper(__u32 sum) {
    sum = (sum & 0xffff) + (sum >> 16);
    sum = (sum & 0xffff) + (sum >> 16);
    return (__u16)~sum;
}

static __always_inline void update_csum32(__sum16 *csum, __be32 old_val, __be32 new_val, int is_udp) {
    __u32 old_h = bpf_ntohl(old_val);
    __u32 new_h = bpf_ntohl(new_val);
    __u32 sum = (~bpf_ntohs(*csum) & 0xffff);
    sum += (~(old_h >> 16) & 0xffff) + (~(old_h & 0xffff) & 0xffff);
    sum += (new_h >> 16) + (new_h & 0xffff);
    __u16 folded = csum_fold_helper(sum);
    if (is_udp && folded == 0)
        folded = 0xffff;
    *csum = bpf_htons(folded);
}

static __always_inline void update_csum16(__sum16 *csum, __be16 old_val, __be16 new_val, int is_udp) {
    __u32 sum = (~bpf_ntohs(*csum) & 0xffff);
    sum += (~bpf_ntohs(old_val) & 0xffff) + bpf_ntohs(new_val);
    __u16 folded = csum_fold_helper(sum);
    if (is_udp && folded == 0)
        folded = 0xffff;
    *csum = bpf_htons(folded);
}

SEC("xdp")
int xdp_firewall(struct xdp_md *ctx) {
    void *data = (void *)(long)ctx->data;
    void *data_end = (void *)(long)ctx->data_end;

    struct ethhdr *eth = data;
    if ((void *)(eth + 1) > data_end)
        return XDP_PASS;

    if (eth->h_proto != bpf_htons(ETH_P_IP))
        return XDP_PASS;

    struct iphdr *ip = (void *)(eth + 1);
    if ((void *)(ip + 1) > data_end)
        return XDP_PASS;

    __u32 src_ip = ip->saddr;

    // 1. Fast-path: In-kernel IP block (< 0.84 µs)
    __u64 *drop_counter = bpf_map_lookup_elem(&blocked_ip_map, &src_ip);
    if (drop_counter) {
        __sync_fetch_and_add(drop_counter, 1);
        return XDP_DROP;
    }

    // 2. Idea D: Transparent Honeynet Redirection
    struct deception_target *decoy = bpf_map_lookup_elem(&deception_map, &src_ip);
    if (decoy) {
        __sync_fetch_and_add(&decoy->hit_counter, 1);
        __be32 old_dst_ip = ip->daddr;
        __be32 new_dst_ip = decoy->decoy_ip;
        ip->daddr = new_dst_ip;
        update_csum32(&ip->check, old_dst_ip, new_dst_ip, 0);

        __u32 ip_hlen = ip->ihl * 4;
        if (ip_hlen >= sizeof(struct iphdr) && ip_hlen <= 60) {
            void *l4 = (void *)ip + ip_hlen;
            if (ip->protocol == IPPROTO_TCP) {
                struct tcphdr *tcp = l4;
                if ((void *)(tcp + 1) <= data_end) {
                    update_csum32(&tcp->check, old_dst_ip, new_dst_ip, 0);
                    if (decoy->decoy_port != 0 && tcp->dest != decoy->decoy_port) {
                        __be16 old_port = tcp->dest;
                        tcp->dest = decoy->decoy_port;
                        update_csum16(&tcp->check, old_port, decoy->decoy_port, 0);
                    }
                }
            } else if (ip->protocol == IPPROTO_UDP) {
                struct udphdr *udp = l4;
                if ((void *)(udp + 1) <= data_end) {
                    if (udp->check != 0)
                        update_csum32(&udp->check, old_dst_ip, new_dst_ip, 1);
                    if (decoy->decoy_port != 0 && udp->dest != decoy->decoy_port) {
                        __be16 old_port = udp->dest;
                        udp->dest = decoy->decoy_port;
                        if (udp->check != 0)
                            update_csum16(&udp->check, old_port, decoy->decoy_port, 1);
                    }
                }
            }
        }
        if (decoy->rewrite_mac) {
            #pragma unroll
            for (int i = 0; i < 6; i++)
                eth->h_dest[i] = decoy->decoy_mac[i];
        }
        return XDP_PASS;
    }

    // 3. Idea B: 5G/6G GTP-U & UPF Network Slicing Inspection
    if (ip->protocol == IPPROTO_UDP) {
        __u32 outer_ip_hlen = ip->ihl * 4;
        if (outer_ip_hlen >= sizeof(struct iphdr) && outer_ip_hlen <= 60) {
            struct udphdr *udp = (void *)ip + outer_ip_hlen;
            if ((void *)(udp + 1) <= data_end && udp->dest == bpf_htons(GTPU_PORT)) {
                struct gtpuhdr *gtpu = (void *)(udp + 1);
                if ((void *)(gtpu + 1) <= data_end && gtpu->msg_type == GTPU_G_PDU) {
                    __u32 teid = bpf_ntohl(gtpu->teid);

                    struct slice_policy *policy = bpf_map_lookup_elem(&teid_slice_map, &teid);
                    if (!policy) {
                        inc_slice_drop(0);
                        return XDP_DROP;
                    }

                    // Compute inner IP offset safely across optional & chained extension headers
                    void *cursor = (void *)(gtpu + 1);
                    if (gtpu->flags & 0x07) {
                        if (cursor + 4 > data_end)
                            return XDP_DROP;
                        __u8 next_ext = *((__u8 *)cursor + 3);
                        cursor += 4;

                        if (gtpu->flags & GTPU_FLAG_EXT) {
                            #pragma unroll
                            for (int ext_i = 0; ext_i < 4; ext_i++) {
                                if (next_ext == 0)
                                    break;
                                if (cursor + 4 > data_end)
                                    return XDP_DROP;
                                __u8 ext_len_units = *((__u8 *)cursor);
                                if (ext_len_units == 0)
                                    return XDP_DROP;
                                __u32 ext_bytes = (__u32)ext_len_units * 4;
                                if (cursor + ext_bytes > data_end)
                                    return XDP_DROP;
                                next_ext = *((__u8 *)cursor + ext_bytes - 1);
                                cursor += ext_bytes;
                            }
                        }
                    }

                    struct iphdr *inner_ip = cursor;
                    if ((void *)(inner_ip + 1) <= data_end && inner_ip->version == 4) {
                        __u32 inner_ip_hlen = inner_ip->ihl * 4;
                        if (inner_ip_hlen >= sizeof(struct iphdr) && inner_ip_hlen <= 60) {
                            // Enforce allowed_inner_ip when configured and isolation is strict
                            if (policy->isolation_level == 0 && policy->allowed_inner_ip != 0 &&
                                inner_ip->saddr != policy->allowed_inner_ip &&
                                inner_ip->daddr != policy->allowed_inner_ip) {
                                __sync_fetch_and_add(&policy->violation_counter, 1);
                                inc_slice_drop(policy->sst);
                                return XDP_DROP;
                            }

                            void *inner_l4 = (void *)inner_ip + inner_ip_hlen;
                            __u16 inner_dport = 0;

                            if (inner_ip->protocol == IPPROTO_TCP) {
                                struct tcphdr *inner_tcp = inner_l4;
                                if ((void *)(inner_tcp + 1) <= data_end)
                                    inner_dport = bpf_ntohs(inner_tcp->dest);
                            } else if (inner_ip->protocol == IPPROTO_UDP) {
                                struct udphdr *inner_udp = inner_l4;
                                if ((void *)(inner_udp + 1) <= data_end)
                                    inner_dport = bpf_ntohs(inner_udp->dest);
                            }

                            bool port_allowed = false;
                            #pragma unroll
                            for (int i = 0; i < 4; i++) {
                                if (policy->allowed_ports[i] != 0 && policy->allowed_ports[i] == inner_dport)
                                    port_allowed = true;
                            }

                            if (!port_allowed && policy->isolation_level == 0) {
                                __sync_fetch_and_add(&policy->violation_counter, 1);
                                inc_slice_drop(policy->sst);
                                return XDP_DROP;
                            }

                            __sync_fetch_and_add(&policy->packet_counter, 1);
                        }
                    }
                }
            }
        }
    }

    // 4. Normal AF_XDP Zero-Copy userspace redirection
    return bpf_redirect_map(&xsks_map, ctx->rx_queue_index, XDP_PASS);
}

char _license[] SEC("license") = "GPL";