#include <log.h>
#include <mcpelauncher/linker.h>
#include "symbols.h"

void (*Mouse::feed)(char, char, short, short, short, short);

int *Keyboard::_states;
std::vector<Keyboard::InputEvent> *Keyboard::_inputs;
int *Keyboard::_gameControllerId;

void SymbolsHelper::initSymbols(void *handle) {
    Mouse::feed = (void (*)(char, char, short, short, short, short)) linker::dlsym(handle, "_ZN5Mouse4feedEccssss");
    if (!Mouse::feed)
        Log::warn("Symbols", "Mouse::feed not found (stripped)");

    Keyboard::_states = (int *) linker::dlsym(handle, "_ZN8Keyboard7_statesE");
    Keyboard::_inputs = (std::vector<Keyboard::InputEvent> *) linker::dlsym(handle, "_ZN8Keyboard7_inputsE");
    Keyboard::_gameControllerId = (int *) linker::dlsym(handle, "_ZN8Keyboard17_gameControllerIdE");
    if (!Keyboard::_states)
        Log::warn("Symbols", "Keyboard symbols not found (stripped)");
}