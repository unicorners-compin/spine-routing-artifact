#include "sim_runner.h"
#include <iostream>
int main(int argc, char **argv) {
  try {
    auto config = neura::ParseCommandLine(argc, argv);
    auto result = neura::RunSimulation(config);
    std::cout << result.Json();
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "neura_v2_sim: " << e.what() << '\n';
    return 1;
  }
}
