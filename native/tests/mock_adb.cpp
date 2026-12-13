#include <iostream>
#include <string_view>

int main(int argc, char **argv) {
    using namespace std::literals;
    if (argc == 2 && argv[1] == "devices"sv) {
        std::cout << "List of devices attached\nci-phone\tdevice\n";
        return 0;
    }
    if (argc == 6 && argv[1] == "-s"sv && argv[2] == "ci-phone"sv &&
        argv[3] == "shell"sv && argv[4] == "-T"sv && argv[5] == "ls -1Ap '/sdcard'/"sv) {
        std::cout << "Download/\nMusic/\nnotes.txt\n";
        return 0;
    }
    return 1;
}
