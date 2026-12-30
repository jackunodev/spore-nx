// The last step of a frame, shared by the PC and the Switch: finished picture and mouse pointer onto the window.
#pragma once
// Draws the first colour attachment of framebuffer (w x h, top row first) over the whole window (window_w x window_h).
// Changes OpenGL state freely except the vertex array binding.
void draw_picture(unsigned framebuffer, int w, int h, unsigned window_framebuffer, int window_w, int window_h, int pointer);
