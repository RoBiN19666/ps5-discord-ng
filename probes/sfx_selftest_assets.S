.section .rodata

.global dng_sfx_user_join
.global dng_sfx_user_join_end
.global dng_sfx_user_leave
.global dng_sfx_user_leave_end
.global dng_sfx_stream_started
.global dng_sfx_stream_started_end
.global dng_sfx_stream_ended
.global dng_sfx_stream_ended_end

dng_sfx_user_join:
    .short 1000, -1000, 2000, -2000
dng_sfx_user_join_end:

dng_sfx_user_leave:
    .short -1000, 1000, -2000, 2000
dng_sfx_user_leave_end:

dng_sfx_stream_started:
    .short 1500, -1500, 2500, -2500
dng_sfx_stream_started_end:

dng_sfx_stream_ended:
    .short -1500, 1500, -2500, 2500
dng_sfx_stream_ended_end:
