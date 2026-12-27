# Hand

Finds a hand in camera pictures and steers the pointer with its index finger. Plain C++20 without other libraries. On a Mac it uses Accelerate, on Intel and AMD processors AVX2 where they have it.

| File | What it does |
| --- | --- |
| `model` | Reads Google's hand landmarker, a ZIP file with two TensorFlow Lite models. FluxDesk downloads it on demand, see `src/handmodel.h`. |
| `net`, `kernels`, `helpers` | Run a model on the processor. Each step is shared by as many threads as it takes to be in time. |
| `lens` | Shows the models the part of a picture they need, brighter and with less noise in little light. Also tells how far that part moved since the last picture. |
| `tracker` | Finds a palm, then follows the 21 points of the hand from picture to picture. |
| `pilot` | Turns those points into movements, clicks, drags and turns of the wheel. |

## Rules it keeps

- No picture takes both models, and nothing is calculated for a picture that shows nothing new.
- The results of the models are those of TensorFlow Lite, to four decimals.
- The model finds a finger about half a pixel elsewhere in each picture. How far the picture itself moved under the finger is known ten times better, so that leads, and the model only keeps it from drifting away. It also carries the hand where the model does not know it, such as a finger that points right at the camera.
- Only the tip of the index finger moves the pointer. While that finger bends or cannot be seen well, the hand below it goes on. The other fingers never move it.
- Fingers are measured in the picture, from the tip of the thumb to the last part of the other finger. The depth that the model gives is of no use for that.
- When people point, their thumb rests on the middle finger, and with two fingers up it rests on the ring finger. So a right click and a double click need the other fingers up.
- A hand that turns to the camera looks as if thumb and index finger met. A click needs fingers that came together and stopped, a palm that is seen at nearly its full length, and a hand that hardly moves.
- A click lands where the pointer was before the fingers began to close.
- A mouse that moves always goes first.

## Where the numbers come from

They were measured, not guessed: on the webcam videos of the [IPN Hand dataset](https://gibranbenitez.github.io/IPN_Hand/), in which people point, click and zoom in front of their own computers, on its checked landmarks [VERA-Hand](https://gibranbenitez.github.io/VERA_Hand/), and on photos of 218 people from the [Sign Language Digits Dataset](https://github.com/ardamavi/Sign-Language-Digits-Dataset). None of those pictures are part of this project. On such webcam videos this model finds the points of a hand better than RTMPose, WiLoR and even a model with a billion weights, see the paper on VERA-Hand.

`tests/hand.cpp` checks all of it without a camera. `FluxHandCheck --play MODEL CLIP WIDTH HEIGHT` plays a raw NV12 video through the whole feature.
