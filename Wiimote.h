

#ifndef __WIIMOTE_H__
#define __WIIMOTE_H__


#include <cstdint>
#include <wiiuse/wpad.h>


class Wiimote{
private:
        int error = 0;
        bool isErrorImpl(void);

public:
        Wiimote(void);
        ~Wiimote(void);
        static bool isError(void);
        static int32_t getError(void);

        static uint32_t getButtons(void);
        static bool getPointer(float* x, float* y);
        static bool getNunchuck(uint32_t* axis, const uint32_t x_pos, const uint32_t x_neg, const uint32_t y_pos, const uint32_t y_neg);
        static int32_t scanWiimote(void);
};

int Init_Wiimote(void);



//extern Wiimote s_wiimote;

#endif // __WIIMOTE_H__
