// C++ exceptions: catch by type, destructors during unwind, rethrow, and a throw across a system callback.
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

struct Noisy {
    std::string name;
    explicit Noisy(std::string n) : name(std::move(n)) { std::printf("make %s\n", name.c_str()); }
    ~Noisy() { std::printf("drop %s\n", name.c_str()); }
};

static int depth_throw(int n)
{
    Noisy guard("level " + std::to_string(n));
    if (n == 0)
        throw std::runtime_error("bottom");
    return depth_throw(n - 1) + 1;
}

static int compare_throws(const void *a, const void *b)
{
    int x = *static_cast<const int *>(a), y = *static_cast<const int *>(b);
    if (x == 13 || y == 13)
        throw 13;
    return (x > y) - (x < y);
}

int main()
{
    try {
        depth_throw(3);
    } catch (const std::exception &e) {
        std::printf("caught %s\n", e.what());
    }
    try {
        try {
            throw std::string("inner");
        } catch (std::string &s) {
            std::printf("first %s\n", s.c_str());
            s += " again";
            throw;
        }
    } catch (const std::string &s) {
        std::printf("rethrown %s\n", s.c_str());
    }
    std::vector<int> v = {5, 9, 13, 2, 7};
    try {
        Noisy around("qsort");
        std::qsort(v.data(), v.size(), sizeof(int), compare_throws);
        std::printf("not reached\n");
    } catch (int k) {
        std::printf("caught %d across qsort\n", k);
    }
    std::vector<std::string> words;
    for (int i = 0; i < 5; i++)
        words.push_back(std::string(static_cast<size_t>(i + 1), static_cast<char>('a' + i)));
    std::string all;
    for (auto &w : words)
        all += w + ",";
    std::printf("%s\n", all.c_str());
    return 0;
}
