# Thread Module

Threading utilities, thread management, and thread pool.

## thread Class

POSIX thread wrapper for PS4.

```cpp
#include <libpsutil.h>

// Thread function
void my_thread_func(void* arg) {
    int* value = static_cast<int*>(arg);
    while (true) {
        // Do work
        psutil::thread::sleep(100);  // Sleep 100ms
    }
}

// Create and start thread
int data = 42;
psutil::thread worker(my_thread_func, "WorkerThread", &data, 0, false);

// Check state
if (worker.is_running()) {
    // Thread is active
}

// Wait for thread to complete
if (worker.joinable()) {
    worker.join();
}

// Or detach
worker.detach();

// Stop thread
worker.stop();
```

## Threading Namespace

System-wide thread management.

```cpp
// Get current thread
posix_thread* current = psutil::threading::get_current();

// Find threads
posix_thread* thread = psutil::threading::get_by_id(threadId);
posix_thread* thread = psutil::threading::get_by_name("WorkerThread");

// Get thread name
std::string name = psutil::threading::get_name(thread);

// List all threads
std::vector<posix_thread*> threads = psutil::threading::get_threads();
size_t count = psutil::threading::count();
```

### Thread Control

```cpp
// Freeze/unfreeze threads (useful for debugging or memory operations)
psutil::threading::freeze(thread);
psutil::threading::unfreeze(thread);

// Freeze all threads except current
auto frozen = psutil::threading::freeze(true, false);
// ... do critical work ...
psutil::threading::unfreeze(frozen);
```

### Thread Creation

```cpp
// Create with more control
ScePthread thread = psutil::threading::create(
    "MyThread",
    [](void* arg) -> void* {
        // Thread work
        return nullptr;
    },
    true,  // joinable
    nullptr  // arg
);

psutil::threading::join(thread);
// Or
psutil::threading::detach(thread);
```

### Sleep

```cpp
psutil::threading::sleep(1000);  // Sleep 1 second
```

## Thread Pool

Efficient task execution across multiple worker threads.

```cpp
#include <libpsutil.h>

// Push tasks and get futures
auto future1 = psutil::thread_pool::push([]() {
    return expensive_calculation();
});

auto future2 = psutil::thread_pool::push([](int x) {
    return x * 2;
}, 21);

// Wait for results
int result1 = future1.get();
int result2 = future2.get();  // 42

// Push tasks with arguments
auto future = psutil::thread_pool::push(process_data, data, size);
```

## Use Cases

### Background Loading

```cpp
auto loadFuture = psutil::thread_pool::push([path]() {
    return load_texture(path);
});

// Continue main thread work...

// Get loaded texture when needed
Texture* tex = loadFuture.get();
```

### Parallel Processing

```cpp
std::vector<std::future<int>> futures;

for (int i = 0; i < 10; i++) {
    futures.push_back(psutil::thread_pool::push(process_chunk, i));
}

// Collect results
for (auto& f : futures) {
    results.push_back(f.get());
}
```
