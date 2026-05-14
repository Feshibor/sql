#pragma once

#include "types.h"
#include <vector>
#include <optional>
#include <string>
#include <fstream>
#include <algorithm>
#include <stdexcept>
#include <cstring>

class BStarPlusTree {
public:
    static constexpr int MAX_KEYS = 9;
    static constexpr int MIN_KEYS = 6;

private:
    struct Node {
        bool is_leaf = true;
        std::vector<Value> keys;
        std::vector<uint64_t> rowids;
        std::vector<int32_t> children;
        int32_t next = -1;

        bool full() const {
            return (int)keys.size() >= MAX_KEYS;
        }

        bool has_room() const {
            return (int)keys.size() < MAX_KEYS;
        }

        bool underflow_nonroot() const {
            return (int)keys.size() < MIN_KEYS;
        }
    };

    std::vector<Node> nodes_;
    int32_t root_ = -1;

    int32_t alloc(bool is_leaf) {
        nodes_.push_back({});
        nodes_.back().is_leaf = is_leaf;
        return (int32_t)(nodes_.size() - 1);
    }

    static int child_idx(const Node& n, const Value& key) {
        auto it = std::upper_bound(n.keys.begin(), n.keys.end(), key);
        return (int)(it - n.keys.begin());
    }

    static int leaf_idx(const Node& n, const Value& key) {
        auto it = std::lower_bound(n.keys.begin(), n.keys.end(), key);
        return (int)(it - n.keys.begin());
    }

    using Path = std::vector<std::pair<int32_t, int>>;

    int32_t find_leaf(const Value& key, Path& path) const {
        int32_t cur = root_;
        while (cur != -1 && !nodes_[cur].is_leaf) {
            int p = child_idx(nodes_[cur], key);
            path.push_back({cur, p});
            cur = nodes_[cur].children[p];
        }
        return cur;
    }

    void leaf_insert(int32_t idx, int pos, const Value& k, uint64_t rowid) {
        auto& n = nodes_[idx];
        n.keys.insert(n.keys.begin() + pos, k);
        n.rowids.insert(n.rowids.begin() + pos, rowid);
    }

    void leaf_remove(int32_t idx, int pos) {
        auto& n = nodes_[idx];
        n.keys.erase(n.keys.begin() + pos);
        n.rowids.erase(n.rowids.begin() + pos);
    }

    void internal_insert(int32_t idx, int pos, const Value& sep, int32_t right_child) {
        auto& n = nodes_[idx];
        n.keys.insert(n.keys.begin() + pos, sep);
        n.children.insert(n.children.begin() + pos + 1, right_child);
    }

    void internal_remove(int32_t idx, int pos) {
        auto& n = nodes_[idx];
        n.keys.erase(n.keys.begin() + pos);
        n.children.erase(n.children.begin() + pos + 1);
    }

    void fix_leaf_overflow(int32_t leaf, Path& path) {
        if (path.empty()) {
            int32_t new_leaf = alloc(true);
            Node& L = nodes_[leaf];
            Node& R = nodes_[new_leaf];
            int mid = (int)L.keys.size() / 2;
            R.keys.assign(L.keys.begin() + mid, L.keys.end());
            R.rowids.assign(L.rowids.begin() + mid, L.rowids.end());
            R.next = L.next;
            L.keys.resize(mid);
            L.rowids.resize(mid);
            L.next = new_leaf;

            int32_t new_root = alloc(false);
            nodes_[new_root].keys = {R.keys.front()};
            nodes_[new_root].children = {leaf, new_leaf};
            root_ = new_root;
            return;
        }

        auto [par, cpos] = path.back();
        auto& parent = nodes_[par];

        if (cpos > 0) {
            int32_t left = parent.children[cpos - 1];
            if (nodes_[left].has_room()) {
                redistribute_leaves(par, cpos - 1, cpos);
                return;
            }
        }

        if (cpos < (int)parent.children.size() - 1) {
            int32_t right = parent.children[cpos + 1];
            if (nodes_[right].has_room()) {
                redistribute_leaves(par, cpos, cpos + 1);
                return;
            }
        }

        if (cpos > 0) {
            split_leaves_2to3(par, cpos - 1, path);
        } else {
            split_leaves_2to3(par, cpos, path);
        }
    }

    void redistribute_leaves(int32_t par, int lpos, int rpos) {
        int32_t L = nodes_[par].children[lpos];
        int32_t R = nodes_[par].children[rpos];

        std::vector<Value> all_keys;
        std::vector<uint64_t> all_rowids;
        all_keys.insert(all_keys.end(), nodes_[L].keys.begin(), nodes_[L].keys.end());
        all_keys.insert(all_keys.end(), nodes_[R].keys.begin(), nodes_[R].keys.end());
        all_rowids.insert(all_rowids.end(), nodes_[L].rowids.begin(), nodes_[L].rowids.end());
        all_rowids.insert(all_rowids.end(), nodes_[R].rowids.begin(), nodes_[R].rowids.end());

        int total = (int)all_keys.size();
        int lsize = (total + 1) / 2;
        nodes_[L].keys.assign(all_keys.begin(), all_keys.begin() + lsize);
        nodes_[L].rowids.assign(all_rowids.begin(), all_rowids.begin() + lsize);
        nodes_[R].keys.assign(all_keys.begin() + lsize, all_keys.end());
        nodes_[R].rowids.assign(all_rowids.begin() + lsize, all_rowids.end());
        nodes_[par].keys[lpos] = nodes_[R].keys.front();
    }

    void split_leaves_2to3(int32_t par, int lpos, Path& path) {
        int32_t L = nodes_[par].children[lpos];
        int32_t R = nodes_[par].children[lpos + 1];

        std::vector<Value> all_k;
        std::vector<uint64_t> all_r;
        all_k.insert(all_k.end(), nodes_[L].keys.begin(), nodes_[L].keys.end());
        all_k.insert(all_k.end(), nodes_[R].keys.begin(), nodes_[R].keys.end());
        all_r.insert(all_r.end(), nodes_[L].rowids.begin(), nodes_[L].rowids.end());
        all_r.insert(all_r.end(), nodes_[R].rowids.begin(), nodes_[R].rowids.end());

        int total = (int)all_k.size();
        int s1 = (total + 2) / 3;
        int s2 = (total + 2) / 3;
        int s3 = total - s1 - s2;

        int32_t M = alloc(true);
        nodes_[M].next = R;
        nodes_[L].next = M;

        nodes_[L].keys.assign(all_k.begin(), all_k.begin() + s1);
        nodes_[L].rowids.assign(all_r.begin(), all_r.begin() + s1);
        nodes_[M].keys.assign(all_k.begin() + s1, all_k.begin() + s1 + s2);
        nodes_[M].rowids.assign(all_r.begin() + s1, all_r.begin() + s1 + s2);
        nodes_[R].keys.assign(all_k.begin() + s1 + s2, all_k.end());
        nodes_[R].rowids.assign(all_r.begin() + s1 + s2, all_r.end());

        nodes_[par].keys[lpos] = nodes_[M].keys.front();
        nodes_[par].keys.insert(nodes_[par].keys.begin() + lpos + 1, nodes_[R].keys.front());
        nodes_[par].children.insert(nodes_[par].children.begin() + lpos + 1, M);

        path.pop_back();
        if ((int)nodes_[par].keys.size() > MAX_KEYS) {
            fix_internal_overflow(par, path);
        }
        (void)s3;
    }

    void fix_internal_overflow(int32_t node, Path& path) {
        if (path.empty()) {
            int32_t new_node = alloc(false);
            Node& N = nodes_[node];
            int mid = (int)N.keys.size() / 2;
            Value up_key = N.keys[mid];
            nodes_[new_node].keys.assign(N.keys.begin() + mid + 1, N.keys.end());
            nodes_[new_node].children.assign(N.children.begin() + mid + 1, N.children.end());
            N.keys.resize(mid);
            N.children.resize(mid + 1);

            int32_t new_root = alloc(false);
            nodes_[new_root].keys = {up_key};
            nodes_[new_root].children = {node, new_node};
            root_ = new_root;
            return;
        }

        auto [par, cpos] = path.back();
        auto& parent = nodes_[par];

        if (cpos > 0) {
            int32_t left = parent.children[cpos - 1];
            if (nodes_[left].has_room()) {
                redistribute_internal(par, cpos - 1, cpos);
                return;
            }
        }

        if (cpos < (int)parent.children.size() - 1) {
            int32_t right = parent.children[cpos + 1];
            if (nodes_[right].has_room()) {
                redistribute_internal(par, cpos, cpos + 1);
                return;
            }
        }

        int32_t new_node = alloc(false);
        Node& N = nodes_[node];
        int mid = (int)N.keys.size() / 2;
        Value up_key = N.keys[mid];
        nodes_[new_node].keys.assign(N.keys.begin() + mid + 1, N.keys.end());
        nodes_[new_node].children.assign(N.children.begin() + mid + 1, N.children.end());
        N.keys.resize(mid);
        N.children.resize(mid + 1);

        path.pop_back();
        internal_insert(par, cpos, up_key, new_node);
        if ((int)nodes_[par].keys.size() > MAX_KEYS) {
            fix_internal_overflow(par, path);
        }
    }

    void redistribute_internal(int32_t par, int lpos, int rpos) {
        int32_t L = nodes_[par].children[lpos];
        int32_t R = nodes_[par].children[rpos];

        std::vector<Value> all_k;
        std::vector<int32_t> all_c;
        all_k.insert(all_k.end(), nodes_[L].keys.begin(), nodes_[L].keys.end());
        all_k.push_back(nodes_[par].keys[lpos]);
        all_k.insert(all_k.end(), nodes_[R].keys.begin(), nodes_[R].keys.end());
        all_c.insert(all_c.end(), nodes_[L].children.begin(), nodes_[L].children.end());
        all_c.insert(all_c.end(), nodes_[R].children.begin(), nodes_[R].children.end());

        int total_k = (int)all_k.size();
        int lsize = total_k / 2;
        Value new_sep = all_k[lsize];

        nodes_[L].keys.assign(all_k.begin(), all_k.begin() + lsize);
        nodes_[R].keys.assign(all_k.begin() + lsize + 1, all_k.end());

        int lchildren = lsize + 1;
        nodes_[L].children.assign(all_c.begin(), all_c.begin() + lchildren);
        nodes_[R].children.assign(all_c.begin() + lchildren, all_c.end());

        nodes_[par].keys[lpos] = new_sep;
    }

    void fix_leaf_underflow(int32_t leaf, Path& path) {
        if (path.empty()) return;

        auto [par, cpos] = path.back();

        if (cpos > 0) {
            int32_t left = nodes_[par].children[cpos - 1];
            if ((int)nodes_[left].keys.size() > MIN_KEYS) {
                nodes_[leaf].keys.insert(nodes_[leaf].keys.begin(), nodes_[left].keys.back());
                nodes_[leaf].rowids.insert(nodes_[leaf].rowids.begin(), nodes_[left].rowids.back());
                nodes_[left].keys.pop_back();
                nodes_[left].rowids.pop_back();
                nodes_[par].keys[cpos - 1] = nodes_[leaf].keys.front();
                return;
            }
        }

        if (cpos < (int)nodes_[par].children.size() - 1) {
            int32_t right = nodes_[par].children[cpos + 1];
            if ((int)nodes_[right].keys.size() > MIN_KEYS) {
                nodes_[leaf].keys.push_back(nodes_[right].keys.front());
                nodes_[leaf].rowids.push_back(nodes_[right].rowids.front());
                nodes_[right].keys.erase(nodes_[right].keys.begin());
                nodes_[right].rowids.erase(nodes_[right].rowids.begin());
                nodes_[par].keys[cpos] = nodes_[right].keys.front();
                return;
            }
        }

        if (cpos > 0) {
            int32_t left = nodes_[par].children[cpos - 1];
            nodes_[left].keys.insert(nodes_[left].keys.end(), nodes_[leaf].keys.begin(), nodes_[leaf].keys.end());
            nodes_[left].rowids.insert(nodes_[left].rowids.end(), nodes_[leaf].rowids.begin(), nodes_[leaf].rowids.end());
            nodes_[left].next = nodes_[leaf].next;
            nodes_[par].keys.erase(nodes_[par].keys.begin() + cpos - 1);
            nodes_[par].children.erase(nodes_[par].children.begin() + cpos);
        } else {
            int32_t right = nodes_[par].children[cpos + 1];
            nodes_[leaf].keys.insert(nodes_[leaf].keys.end(), nodes_[right].keys.begin(), nodes_[right].keys.end());
            nodes_[leaf].rowids.insert(nodes_[leaf].rowids.end(), nodes_[right].rowids.begin(), nodes_[right].rowids.end());
            nodes_[leaf].next = nodes_[right].next;
            nodes_[par].keys.erase(nodes_[par].keys.begin() + cpos);
            nodes_[par].children.erase(nodes_[par].children.begin() + cpos + 1);
        }

        path.pop_back();

        if (par == root_) {
            if (nodes_[par].keys.empty() && !nodes_[par].children.empty()) {
                root_ = nodes_[par].children[0];
            }
            return;
        }

        if (nodes_[par].underflow_nonroot()) {
            fix_internal_underflow(par, path);
        }
    }

    void fix_internal_underflow(int32_t node, Path& path) {
        if (path.empty()) {
            if (nodes_[node].keys.empty() && !nodes_[node].children.empty()) {
                root_ = nodes_[node].children[0];
            }
            return;
        }

        auto [par, cpos] = path.back();

        if (cpos > 0) {
            int32_t left = nodes_[par].children[cpos - 1];
            if ((int)nodes_[left].keys.size() > MIN_KEYS) {
                Value down = nodes_[par].keys[cpos - 1];
                nodes_[par].keys[cpos - 1] = nodes_[left].keys.back();
                nodes_[left].keys.pop_back();
                int32_t moved_child = nodes_[left].children.back();
                nodes_[left].children.pop_back();
                nodes_[node].keys.insert(nodes_[node].keys.begin(), down);
                nodes_[node].children.insert(nodes_[node].children.begin(), moved_child);
                return;
            }
        }

        if (cpos < (int)nodes_[par].children.size() - 1) {
            int32_t right = nodes_[par].children[cpos + 1];
            if ((int)nodes_[right].keys.size() > MIN_KEYS) {
                Value down = nodes_[par].keys[cpos];
                nodes_[par].keys[cpos] = nodes_[right].keys.front();
                nodes_[right].keys.erase(nodes_[right].keys.begin());
                int32_t moved_child = nodes_[right].children.front();
                nodes_[right].children.erase(nodes_[right].children.begin());
                nodes_[node].keys.push_back(down);
                nodes_[node].children.push_back(moved_child);
                return;
            }
        }

        if (cpos > 0) {
            int32_t left = nodes_[par].children[cpos - 1];
            Value sep = nodes_[par].keys[cpos - 1];
            nodes_[left].keys.push_back(sep);
            nodes_[left].keys.insert(nodes_[left].keys.end(), nodes_[node].keys.begin(), nodes_[node].keys.end());
            nodes_[left].children.insert(nodes_[left].children.end(), nodes_[node].children.begin(), nodes_[node].children.end());
            nodes_[par].keys.erase(nodes_[par].keys.begin() + cpos - 1);
            nodes_[par].children.erase(nodes_[par].children.begin() + cpos);
        } else {
            int32_t right = nodes_[par].children[cpos + 1];
            Value sep = nodes_[par].keys[cpos];
            nodes_[node].keys.push_back(sep);
            nodes_[node].keys.insert(nodes_[node].keys.end(), nodes_[right].keys.begin(), nodes_[right].keys.end());
            nodes_[node].children.insert(nodes_[node].children.end(), nodes_[right].children.begin(), nodes_[right].children.end());
            nodes_[par].keys.erase(nodes_[par].keys.begin() + cpos);
            nodes_[par].children.erase(nodes_[par].children.begin() + cpos + 1);
        }

        path.pop_back();

        if (par == root_) {
            if (nodes_[par].keys.empty() && !nodes_[par].children.empty()) {
                root_ = nodes_[par].children[0];
            }
            return;
        }

        if (nodes_[par].underflow_nonroot()) {
            fix_internal_underflow(par, path);
        }
    }

    static void write8(std::ofstream& f, uint8_t v) {
        f.write((char*)&v, 1);
    }

    static void write32(std::ofstream& f, int32_t v) {
        f.write((char*)&v, 4);
    }

    static void write64(std::ofstream& f, uint64_t v) {
        f.write((char*)&v, 8);
    }

    static uint8_t read8(std::ifstream& f) {
        uint8_t v;
        f.read((char*)&v, 1);
        return v;
    }

    static int32_t read32(std::ifstream& f) {
        int32_t v;
        f.read((char*)&v, 4);
        return v;
    }

    static uint64_t read64(std::ifstream& f) {
        uint64_t v;
        f.read((char*)&v, 8);
        return v;
    }

    static void write_value(std::ofstream& f, const Value& v) {
        write8(f, (uint8_t)v.type);
        write8(f, v.is_null ? 1 : 0);
        if (!v.is_null) {
            if (v.type == DataType::INT) {
                write32(f, v.ival);
            } else {
                uint16_t len = (uint16_t)v.sval.size();
                f.write((char*)&len, 2);
                f.write(v.sval.data(), len);
            }
        }
    }

    static Value read_value(std::ifstream& f) {
        Value v;
        v.type = (DataType)read8(f);
        v.is_null = (read8(f) != 0);
        if (!v.is_null) {
            if (v.type == DataType::INT) {
                v.ival = read32(f);
            } else {
                uint16_t len;
                f.read((char*)&len, 2);
                v.sval.resize(len);
                f.read(&v.sval[0], len);
            }
        }
        return v;
    }

public:
    BStarPlusTree() = default;

    void clear() {
        nodes_.clear();
        root_ = -1;
    }

    bool empty() const {
        return root_ == -1;
    }

    bool save(const std::string& path) const {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return false;

        uint32_t magic = 0xB97EE777u;
        f.write((char*)&magic, 4);
        write32(f, root_);

        uint32_t n = (uint32_t)nodes_.size();
        f.write((char*)&n, 4);

        for (auto& nd : nodes_) {
            write8(f, nd.is_leaf ? 1 : 0);
            uint16_t kc = (uint16_t)nd.keys.size();
            f.write((char*)&kc, 2);
            for (auto& k : nd.keys) {
                write_value(f, k);
            }

            if (nd.is_leaf) {
                for (auto r : nd.rowids) {
                    write64(f, r);
                }
                write32(f, nd.next);
            } else {
                for (auto c : nd.children) {
                    write32(f, c);
                }
            }
        }
        return true;
    }

    bool load(const std::string& path) {
        clear();
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;

        uint32_t magic;
        f.read((char*)&magic, 4);
        if (magic != 0xB97EE777u) return false;

        root_ = read32(f);
        uint32_t n;
        f.read((char*)&n, 4);
        nodes_.resize(n);

        for (auto& nd : nodes_) {
            nd.is_leaf = (read8(f) == 1);
            uint16_t kc;
            f.read((char*)&kc, 2);
            nd.keys.resize(kc);
            for (auto& k : nd.keys) {
                k = read_value(f);
            }

            if (nd.is_leaf) {
                nd.rowids.resize(kc);
                for (auto& r : nd.rowids) {
                    r = read64(f);
                }
                nd.next = read32(f);
            } else {
                nd.children.resize(kc + 1);
                for (auto& c : nd.children) {
                    c = read32(f);
                }
            }
        }
        return true;
    }

    bool insert(const Value& key, uint64_t rowid) {
        if (root_ == -1) {
            root_ = alloc(true);
            nodes_[root_].keys.push_back(key);
            nodes_[root_].rowids.push_back(rowid);
            return true;
        }

        Path path;
        int32_t leaf = find_leaf(key, path);
        int pos = leaf_idx(nodes_[leaf], key);

        if (pos < (int)nodes_[leaf].keys.size() && nodes_[leaf].keys[pos] == key) {
            return false;
        }

        leaf_insert(leaf, pos, key, rowid);
        if ((int)nodes_[leaf].keys.size() > MAX_KEYS) {
            fix_leaf_overflow(leaf, path);
        }
        return true;
    }

    std::optional<uint64_t> find(const Value& key) const {
        if (root_ == -1) return std::nullopt;

        int32_t cur = root_;
        while (!nodes_[cur].is_leaf) {
            cur = nodes_[cur].children[child_idx(nodes_[cur], key)];
        }

        auto& n = nodes_[cur];
        int pos = (int)(std::lower_bound(n.keys.begin(), n.keys.end(), key) - n.keys.begin());
        if (pos < (int)n.keys.size() && n.keys[pos] == key) {
            return n.rowids[pos];
        }
        return std::nullopt;
    }

    bool erase(const Value& key) {
        if (root_ == -1) return false;

        Path path;
        int32_t leaf = find_leaf(key, path);
        auto& n = nodes_[leaf];
        int pos = (int)(std::lower_bound(n.keys.begin(), n.keys.end(), key) - n.keys.begin());
        if (pos >= (int)n.keys.size() || n.keys[pos] != key) {
            return false;
        }

        leaf_remove(leaf, pos);

        if (pos == 0 && !path.empty() && !n.keys.empty()) {
            auto [par, cpos] = path.back();
            if (cpos > 0) {
                nodes_[par].keys[cpos - 1] = n.keys.front();
            }
        }

        if (leaf != root_ && n.underflow_nonroot()) {
            fix_leaf_underflow(leaf, path);
        }
        return true;
    }

    bool update(const Value& old_key, const Value& new_key, uint64_t new_rowid) {
        if (!erase(old_key)) return false;
        return insert(new_key, new_rowid);
    }

    std::vector<uint64_t> all() const {
        std::vector<uint64_t> result;
        if (root_ == -1) return result;

        int32_t cur = root_;
        while (!nodes_[cur].is_leaf) {
            cur = nodes_[cur].children[0];
        }

        while (cur != -1) {
            auto& n = nodes_[cur];
            result.insert(result.end(), n.rowids.begin(), n.rowids.end());
            cur = n.next;
        }
        return result;
    }

    std::vector<uint64_t> range(
        const Value* lo, bool lo_incl,
        const Value* hi, bool hi_incl) const {

        std::vector<uint64_t> result;
        if (root_ == -1) return result;

        int32_t cur;
        if (lo) {
            Path path;
            cur = find_leaf(*lo, path);
        } else {
            cur = root_;
            while (!nodes_[cur].is_leaf) {
                cur = nodes_[cur].children[0];
            }
        }

        while (cur != -1) {
            auto& n = nodes_[cur];
            for (int i = 0; i < (int)n.keys.size(); i++) {
                const Value& k = n.keys[i];
                if (lo) {
                    if (lo_incl && k < *lo) continue;
                    if (!lo_incl && k <= *lo) continue;
                }
                if (hi) {
                    if (hi_incl && k > *hi) break;
                    if (!hi_incl && k >= *hi) break;
                }
                result.push_back(n.rowids[i]);
            }

            if (hi && !n.keys.empty()) {
                Value last = n.keys.back();
                if (hi_incl && last > *hi) break;
                if (!hi_incl && last >= *hi) break;
            }
            cur = n.next;
        }
        return result;
    }
};