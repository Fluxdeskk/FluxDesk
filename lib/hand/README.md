# Hand

Finds a hand in camera pictures and steers the pointer with it. Plain C++20 without other libraries. On a Mac it uses Accelerate, on Intel and AMD processors AVX2 where they have it.

| File | What it does |
| --- | --- |
| `model` | Reads Google's hand landmarker, a ZIP file with two TensorFlow Lite models. FluxDesk downloads it on demand, see `src/handmodel.h`. |
| `net`, `kernels`, `helpers` | Run a model on the processor. Each step is shared by as many threads as it takes to be in time. |
| `lens` | Shows the models the part of a picture they need, brighter and with less noise in little light. |
| `tracker` | Finds a palm, then follows the 21 points of the hand from picture to picture. |
| `pilot` | Turns those points into movements, clicks, drags and turns of the wheel. |

## Rules it keeps

- No picture takes both models, and nothing is calculated for a picture that shows nothing new.
- The results of the models are those of TensorFlow Lite, to four decimals.
- Fingers are measured in the picture, from the tip of the thumb to the last part of the other finger. The depth that the model gives is of no use for that. In photos of about 200 pinches the distance was below 2 cm in 97 of 100, and in none of the open gestures.
- Fingers that close quickly and stop have met, also where the camera sees them a little apart.
- A click lands where the pointer was before the fingers began to close. A pinch moves the whole hand by about 6 mm.
- Only an open hand that points up takes the pointer. A mouse that moves always goes first.

`tests/hand.cpp` checks all of it without a camera. `FluxHandCheck --play MODEL CLIP WIDTH HEIGHT` plays a raw NV12 video through the whole feature.
