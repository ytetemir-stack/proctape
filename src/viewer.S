/* The HTML viewer, embedded into the binary so that it is one file. */
    .section .rodata
    .global viewer_html
    .global viewer_html_end
viewer_html:
    .incbin "web/viewer.html"
viewer_html_end:
    .byte 0

    .section .note.GNU-stack, "", %progbits
