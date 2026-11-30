// ============================================================================
//  guard.hpp — proces-håndtering der aldrig fryser parent (Fastgrundr-filteret):
//  runGuarded kører arbejde i en isoleret child med timeout (pipe-resultat);
//  ved timeout dræbes child med SIGKILL og høstes — ingen zombier, ingen blok.
// ============================================================================
#pragma once

#include <functional>
#include <string>
#include <sys/types.h>

namespace skyggelund::sensors::detail {

// Kør work(fd) i en child; parent læser resultat fra pipe indtil EOF eller
// timeout. Returnerer true hvis child svarede i tide (result = pipe-indhold).
// Ved timeout: SIGKILL + høst, returnerer false.
bool runGuarded(const std::function<void(int)>& work, int timeoutMs, std::string& result);

// Høst child uden at blokere: WNOHANG-poll indtil timeoutMs.
// Returnerer true hvis høstet i tide.
bool reapChildNoBlock(pid_t pid, int timeoutMs);

// Dræb child (SIGKILL) og høst den. Efter SIGKILL dør processen garanteret
// (undtagen D-state), så den afsluttende waitpid returnerer praktisk med det samme —
// så ingen zombie efterlades.
void reapChildKill(pid_t pid, int timeoutMs);

// Åbn path i en ISOLERET child og overfør fd til parent via SCM_RIGHTS over en
// socketpair. Parent venter med poll+deadline; ved timeout dræbes child (SIGKILL)
// og høstes. Returnerer fd >= 0 ved succes, -1 ved fejl/timeout — så et hængt
// open() (kernel-hang) aldrig kan fryse parent-processen.
int openGuarded(const char* path, int flags, int timeoutMs);

}  // namespace skyggelund::sensors::detail
