/*
 * Sema/Own.h
 *
 * Rules of the variables marked `own`.
 */

#ifndef CXXE_SEMA_OWN_H
#define CXXE_SEMA_OWN_H

#include "Core/Common.h"
#include "Ir/Ir.h"

/* Reports the copies of `own` variables and adds the checks that depend on
   their types. Does nothing for a file without any. */
void resolve_own(IR *ir);

#endif /* CXXE_SEMA_OWN_H */
