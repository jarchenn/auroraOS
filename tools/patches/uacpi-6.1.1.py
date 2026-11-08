"""1.4: Aurora's local fixes to the pinned uACPI 6.1.1 (applied by
tools/fetch_deps.py after the archive's SHA-256 was verified; each `old`
must occur exactly once, otherwise the fetch fails). Found by
tools/fuzz_power.py (finding F-1.4-2, D-1.4-9); not in uACPI 7.0.0's
release notes either, so it is carried here until upstream has it.

F-1.4-2: a PkgLength may describe more bytes than the method (or the
enclosing block) holds. begin_block_execution then makes a code block that
ends past the code, and peek_next_op computes `block->end - code_offset`
with an offset beyond the end: the read runs off the method's code buffer
(heap-buffer-overflow under ASan, reached through a GPE method). A
PkgLength reaching past the code, or an inner block ending after its
enclosing block, is malformed AML and is rejected as AML_BAD_ENCODING.

F-1.4-3: an Extended Interrupt descriptor (in a _CRS buffer) whose
interrupt count is larger than the descriptor holds made the AML-to-native
conversion copy count * 4 bytes from past the end of the resource buffer
(and size the native buffer from the count). The count is now checked
against the descriptor's length while the resources are walked
(AML_INVALID_RESOURCE otherwise). Reached in the kernel through _CRS of
the _PRT link devices.
"""

PATCHES = [
    ("source/interpreter.c",
     """    out_pkg->end = out_pkg->begin + size;
    if (uacpi_unlikely(out_pkg->end < out_pkg->begin)) {
        uacpi_error(
            "PkgLength overflow: start=%u, size=%u", out_pkg->begin, size
        );
        return UACPI_STATUS_AML_BAD_ENCODING;
    }
""",
     """    out_pkg->end = out_pkg->begin + size;
    if (uacpi_unlikely(out_pkg->end < out_pkg->begin)) {
        uacpi_error(
            "PkgLength overflow: start=%u, size=%u", out_pkg->begin, size
        );
        return UACPI_STATUS_AML_BAD_ENCODING;
    }

    /* Aurora F-1.4-2: never past the end of the code being executed */
    if (uacpi_unlikely(out_pkg->end > frame->method->size)) {
        uacpi_error(
            "PkgLength past the end of the code: start=%u, size=%u, code=%u",
            out_pkg->begin, size, frame->method->size
        );
        return UACPI_STATUS_AML_BAD_ENCODING;
    }
"""),
    ("source/interpreter.c",
     """    struct package_length *pkg;
    struct code_block *block;

    block = code_block_array_alloc(&cur_frame->code_blocks);
    if (uacpi_unlikely(block == UACPI_NULL))
        return UACPI_STATUS_OUT_OF_MEMORY;

    pkg = &item_array_at(&op_ctx->items, 0)->pkg;
""",
     """    struct package_length *pkg;
    struct code_block *block, *parent;

    /* Aurora F-1.4-2: a block must end inside the block that contains it */
    pkg = &item_array_at(&op_ctx->items, 0)->pkg;
    parent = code_block_array_last(&cur_frame->code_blocks);
    if (uacpi_unlikely(pkg->end > cur_frame->method->size ||
                       (parent != UACPI_NULL && pkg->end > parent->end))) {
        uacpi_error("block [%u..%u] ends outside its enclosing code",
                    pkg->begin, pkg->end);
        return UACPI_STATUS_AML_BAD_ENCODING;
    }

    block = code_block_array_alloc(&cur_frame->code_blocks);
    if (uacpi_unlikely(block == UACPI_NULL))
        return UACPI_STATUS_OUT_OF_MEMORY;

    pkg = &item_array_at(&op_ctx->items, 0)->pkg;
"""),
    ("source/resources.c",
     """        if (spec->type == UACPI_AML_RESOURCE_SERIAL_CONNECTION) {
            struct acpi_resource_serial *serial;
""",
     """        /* Aurora F-1.4-3: the interrupt list must fit the descriptor */
        if (spec->type == UACPI_AML_RESOURCE_EXTENDED_IRQ) {
            struct acpi_resource_extended_irq *eirq;

            eirq = (struct acpi_resource_extended_irq*)data;
            if (uacpi_unlikely(eirq->num_irqs == 0 ||
                               2u + 4u * eirq->num_irqs > resource_size))
                return UACPI_STATUS_AML_INVALID_RESOURCE;
        }

        if (spec->type == UACPI_AML_RESOURCE_SERIAL_CONNECTION) {
            struct acpi_resource_serial *serial;
"""),
]
