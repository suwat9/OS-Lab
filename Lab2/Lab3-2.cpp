/*
 * Lab3-2.cpp - OS Process Creation Demonstration (Linux / POSIX version)
 *
 * เดิมโปรแกรมนี้เขียนด้วย Windows API (CreateProcess, WaitForSingleObject,
 * Sleep, GetCurrentProcessId) จึง compile ไม่ได้บน Linux
 *
 * เวอร์ชันนี้แปลงมาใช้ POSIX system calls ที่ทำงานบน GitHub Codespaces:
 *   CreateProcess        -> fork()
 *   GetCurrentProcessId  -> getpid()
 *   Sleep(ms)            -> nanosleep()
 *   WaitForSingleObject  -> waitpid()
 *   GetExitCodeProcess   -> WIFEXITED() / WEXITSTATUS()
 *   CloseHandle          -> ไม่ต้องใช้ (ไม่มี handle บน Unix)
 *
 * compile:
 *   g++ -std=c++17 -Wall -Wextra -O2 -o Lab3-2 Lab3-2.cpp
 *
 * run:
 *   ./Lab3-2
 */

#define _POSIX_C_SOURCE 200809L

#include <cerrno>
#include <cstring>
#include <ctime>
#include <iostream>
#include <string>

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace std;

// Sleep for the given number of milliseconds (POSIX version of Windows Sleep()).
static void sleepMs(unsigned int milliseconds) {
    struct timespec remaining;
    remaining.tv_sec = milliseconds / 1000;
    remaining.tv_nsec = static_cast<long>(milliseconds % 1000) * 1000000L;

    // nanosleep() may be interrupted by a signal; continue with the
    // remaining time in that case.
    while (nanosleep(&remaining, &remaining) == -1 && errno == EINTR) {
    }
}

// Simulating child process behavior
void childProcess() {
    cout << "\n=== CHILD PROCESS ===" << endl;
    cout << "Child PID: " << getpid() << endl;
    cout << "Child is executing..." << endl;

    // Simulate some work
    for (int i = 1; i <= 3; i++) {
        cout << "Child: Working... " << i << "/3" << endl;
        sleepMs(500);
    }

    cout << "Child: Completed execution" << endl;
    cout << "Child: Exiting with status 0" << endl;
}

// Simulating parent process behavior
void parentProcess(pid_t childPid) {
    cout << "\n=== PARENT PROCESS ===" << endl;
    cout << "Parent PID: " << getpid() << endl;
    cout << "Created child with PID: " << childPid << endl;

    // Demonstrate parent can continue executing
    cout << "\nParent: Continuing execution while child runs..." << endl;
    for (int i = 1; i <= 3; i++) {
        cout << "Parent: Doing work... " << i << "/3" << endl;
        sleepMs(700);
    }

    // Wait for child process to complete (like wait() in Unix)
    cout << "\nParent: Waiting for child process to finish..." << endl;

    int status = 0;
    pid_t result;
    do {
        result = waitpid(childPid, &status, 0);
    } while (result == -1 && errno == EINTR);

    if (result == -1) {
        cerr << "Parent: waitpid failed: " << strerror(errno) << endl;
        return;
    }

    // Get child's exit status
    if (WIFEXITED(status)) {
        cout << "Parent: Child exited with status " << WEXITSTATUS(status) << endl;
    } else if (WIFSIGNALED(status)) {
        cout << "Parent: Child was terminated by signal " << WTERMSIG(status) << endl;
    } else {
        cout << "Parent: Child ended abnormally" << endl;
    }

    cout << "Parent: All done!" << endl;
}

int main(int argc, char* argv[]) {
    // Check if this is the child process
    if (argc > 1 && string(argv[1]) == "child") {
        childProcess();
        return 0;  // Child exits here
    }

    // PARENT PROCESS CODE
    cout << "====================================" << endl;
    cout << "OS PROCESS CREATION DEMONSTRATION" << endl;
    cout << "====================================" << endl;
    cout << "\nConcepts Demonstrated:" << endl;
    cout << "1. Process Creation (fork())" << endl;
    cout << "2. Parent-Child Relationship" << endl;
    cout << "3. Concurrent Execution" << endl;
    cout << "4. Process Synchronization (waitpid)" << endl;
    cout << "5. Exit Status Communication" << endl;
    cout << "====================================" << endl;

    cout << "\nParent: About to create child process..." << endl;
    cout << "Parent PID: " << getpid() << endl;

    // Flush buffered output before fork() so the child does not inherit
    // and print the parent's pending output a second time.
    cout.flush();

    // CREATE NEW PROCESS (fork() in Unix/Linux)
    pid_t pid = fork();

    if (pid < 0) {
        cerr << "fork failed: " << strerror(errno) << endl;
        return 1;
    }

    if (pid == 0) {
        // Child process: fork() returns 0 in the newly created process.
        childProcess();
        cout.flush();
        return 0;  // Child exits here
    }

    // Parent process: fork() returns the child's PID.
    cout << "Parent: Child process created successfully!" << endl;

    // Parent continues execution
    parentProcess(pid);

    cout << "\n====================================" << endl;
    cout << "DEMONSTRATION COMPLETE" << endl;
    cout << "====================================" << endl;

    return 0;
}
