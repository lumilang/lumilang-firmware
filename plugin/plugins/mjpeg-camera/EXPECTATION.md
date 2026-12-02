# mjpeg-camera: what a person sees

The camera screen on the Android app, any size and colour theme.

## Starting

- A picture box with the word "Camera" and the line "Write the camera link into CAMERA_LINK in the script" until the
  script holds a link (a copy of the app with its link in the constant, for the developer session or a store push).
- With a link: "Connecting …", then the first frame in the box (kept in proportion) within a second of the stream
  answering, and "Live, N frames a second" every two seconds.

## When it goes wrong

- The camera answers 401 or another status: "Camera answered HTTP 401, not a stream"; it tries again every ten seconds.
- The link is not a multipart stream: "Not an MJPEG stream (text/html)".
- The stream stops: the last picture stays and "Stream lost (...), retrying in 1 s", then 2, 4 and 8 s, then every 10 s.
- A frame the phone cannot decode: "A frame was refused: ..." and the last picture stays.
- Another app is in front, the screen is off or the wallpaper is hidden: "Paused: nothing shows the picture" and the stream is closed.

## A wrong build

A brace on the glass; a picture at its full size on a small box (the phone decodes at the box's size); a picture that
fills with grey while a frame is refused.
