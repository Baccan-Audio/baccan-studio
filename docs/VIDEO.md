# Video panel — scoring to picture (0.2)

The **Video** panel (View → Video) plays a video file in sync with the Timeline, so music can be
written against picture in real time. One video per project.

## Placement

The project keeps the video in `ProjectModel::video` (`core::VideoModel`), changed only through
the CommandBus (`set_video`, `clear_video`; both undoable, drags coalesce into one step):

| Field | Meaning |
|---|---|
| `path` | The file; a relative path counts from the project's folder |
| `start_beat` | Timeline beat where the video's first shown frame plays |
| `offset_seconds` | How far into the file playback starts (trims the head) |
| `opacity` | 0..1; dims the picture, 0 hides it |

At playhead beat `b` the panel shows the file at `offset_seconds + T(b) - T(start_beat)`, `T` being
the tempo map's seconds (`core::video_time_at`). The picture therefore keeps real time across tempo
changes, like audio clips (D-017). Before `start_beat` and past the end the panel is black and says
when the video starts / that it ended. The Timeline marks the start with a blue *Video* tag in the
marker row.

In the panel: *Open video* (also the folder button in its toolbar), *Timeline start* (drag or type
a beat) and *At playhead*, *Start in file* and *Use current frame* (the frame on screen becomes the
one at the Timeline start), *Opacity*, *Import sound* (the file's sound on a new audio track, lined
up with the picture: clip at `start_beat`, skipping `offset_seconds`) and the remove button.

## Formats and decoding

`core::VideoDecoder` uses FFmpeg (`libavformat`, `libavcodec`) and `libswscale` for the RGBA
conversion. MP4 with H.264 is the target; anything FFmpeg decodes works (MOV, MKV, WebM/VP9, HEVC,
AV1 where the system FFmpeg has the decoder). Built without FFmpeg or without libswscale, the panel
says the build has no video support.

Decoding runs on a thread of its own (`ui::VideoPlayback`), never on the audio thread. The UI asks
for one time per frame; the worker always decodes the newest request, so a heavy file drops frames
rather than falling behind. Decoding forward costs one frame per frame; going back, or more than
1.5 s ahead, seeks to the previous keyframe and decodes from there. Frames are scaled to the size the
panel shows (at most 1920×1080) and uploaded as an ImGui 1.92 managed texture, which both the OpenGL
and the Vulkan renderer handle.

## AI / CLI

MCP `video_set` (`path`, `start_beat`, `offset_seconds`, `opacity`; omitted fields kept; a new path
is opened first and refused with the reason when it cannot play), `video_clear`,
`video_import_sound`; the project summary lists `video`. CLI: `baccan_ctl.py video [show | set
--path F --start-beat B --offset S --opacity O | clear | import-sound]`.

## Not yet

- Containers (`.baccan`) do not embed the video: it stays a reference to the file.
- No frame-accurate output-latency compensation: the picture follows the playhead the UI sees.
- No video export with the mix (see the music visualizer work for rendering video).
