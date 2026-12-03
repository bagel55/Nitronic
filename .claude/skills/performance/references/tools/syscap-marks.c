/* syscap-marks FILE: prints each mark in a Sysprof capture as "time_ns duration_ns group name message". */
#include <stdio.h>
#include <sysprof-capture.h>
int
main (int argc, char **argv)
{
  SysprofCaptureReader *r = sysprof_capture_reader_new (argv[1]);
  SysprofCaptureFrameType type;
  if (!r) { fprintf (stderr, "cannot read %s\n", argv[1]); return 1; }
  while (sysprof_capture_reader_peek_type (r, &type))
    {
      if (type == SYSPROF_CAPTURE_FRAME_MARK)
        {
          const SysprofCaptureMark *m = sysprof_capture_reader_read_mark (r);
          if (!m) break;
          printf ("%lld %lld %d %s\t%s\t%s\n", (long long) m->frame.time, (long long) m->duration, m->frame.pid, m->group, m->name, m->message);
        }
      else if (!sysprof_capture_reader_skip (r))
        break;
    }
  return 0;
}
