// Quitting with a file dialog open destroys the task before its thread is done
// (#82). The old code then wrote into the freed task; an ASan build shows it.
#include "entity/ui/FileDialog.hpp"
#include <gtest/gtest.h>

#include <chrono>
#include <future>

using entity::ui::FileDialogTask;

TEST(FileDialogTask, ThreadMayOutliveTheTask) {
    std::promise<void> close;
    std::promise<void> closed;
    auto returned = closed.get_future();
    auto task = std::make_unique<FileDialogTask>(
        [&closed, gate = close.get_future().share()]() -> std::filesystem::path {
            gate.wait();
            closed.set_value_at_thread_exit();
            return "picked.entity";
        });
    EXPECT_FALSE(task->isDone());
    EXPECT_TRUE(task->result().empty());
    task.reset();
    close.set_value();
    EXPECT_EQ(returned.wait_for(std::chrono::seconds(10)), std::future_status::ready);
}

TEST(FileDialogTask, GivesTheResultWhenDone) {
    FileDialogTask task([] { return std::filesystem::path("picked.entity"); });
    for (int i = 0; i < 1000 && !task.isDone(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(task.isDone());
    EXPECT_EQ(task.result(), "picked.entity");
}
