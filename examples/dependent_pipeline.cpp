#include "aether/executor.hpp"

#include <exception>
#include <iostream>
#include <utility>

int main() {
    try {
        int input = 0;
        int doubled = 0;
        int squared = 0;
        int result = 0;

        aether::TaskGraphBuilder builder;
        const auto source = builder.add_task([&] { input = 7; });
        const auto left = builder.add_task([&] { doubled = 2 * input; });
        const auto right = builder.add_task([&] { squared = input * input; });
        const auto join = builder.add_task([&] { result = doubled + squared; });

        builder.add_dependency(source, left);
        builder.add_dependency(source, right);
        builder.add_dependency(left, join);
        builder.add_dependency(right, join);
        const auto graph = std::move(builder).build();

        aether::Executor executor(2);
        executor.run(graph);
        constexpr int expected = 63;
        std::cout << "tasks=" << graph.size() << " edges=" << graph.edge_count()
                  << " workers=" << executor.worker_count() << " result=" << result
                  << " expected=" << expected << '\n';
        return result == expected ? 0 : 1;
    } catch (const aether::TaskExecutionError& error) {
        std::cerr << "task " << error.task_index() << ": " << error.what() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
