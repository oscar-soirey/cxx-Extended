/*
 * Sema/Properties.h
 *
 * Finds every read and write of a property (`object.name`).
 */

#ifndef CXXE_SEMA_PROPERTIES_H
#define CXXE_SEMA_PROPERTIES_H

#include "Core/Common.h"
#include "Ir/Ir.h"

/* Adds one node per access: N_PROPERTY_ACCESS (read), N_ASSIGN_EXPR or
   N_UNARY_EXPR flagged NF_PROPERTY_OP. node.aux is the N_PROPERTY node, or
   UINT64_MAX when the type of the object is not known: the generated code
   then selects the accessor or the plain member at C++ compile time. */
void resolve_properties(IR *ir);

#endif /* CXXE_SEMA_PROPERTIES_H */
