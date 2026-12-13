

#include "Wiimote.h"
#include "WiiLogger.h"
#include <new>



static Wiimote* s_wiimote = nullptr;
alignas(Wiimote) static uint8_t s_WiimoteBuffer[sizeof(Wiimote)] = {0};


int Init_Wiimote(void) {
        s_wiimote = new(s_WiimoteBuffer) Wiimote();

        /// @todo do some sort of error reporting
        return 0;
}


Wiimote::Wiimote(void) : error(0) {
        s32 ret /*= PAD_Init();
        if(ret != 0){
                Log(LOG_TYPE::LOG_ERROR, "Failed to PAD_Init(): %d", ret);
                error = ret;
                return;
        }
        ret*/ = WPAD_Init();
        if(ret != 0){
                error = ret;
                Log(LOG_TYPE::LOG_ERROR, "Failed to WPAD_Init(): %d", ret);
                return;
        }

        ret = WPAD_SetDataFormat(WPAD_CHAN_0, WPAD_FMT_BTNS_ACC_IR);

        if (ret != 0)
        {
            error = ret;
            Log(LOG_TYPE::LOG_ERROR, "Failed to WPAD_SetDataFormat(): %d", ret);
            return;
        }
        ret = WPAD_SetVRes(0, 640, 480);
        if(ret != 0){
                error = ret;
                Log(LOG_TYPE::LOG_ERROR, "Failed to WPAD_SetVRes(0, %d, %d)", 640, 480);
                return;
        }
                Log("Successfully init GC and Wii controls");
                /// @todo determine the order of logger vs all the other static classes
                // otherwise logger may init after the static classes and then we dont get these messages
}


Wiimote::~Wiimote(void) {
        // WPAD_Shutdown();
        /// @todo make sure this is actually uncommented out
        /// when not debugging

}

bool Wiimote::isErrorImpl(void) {
        return error != 0;
}

bool Wiimote::isError(void) {
        return s_wiimote->isErrorImpl();
}

int32_t Wiimote::getError(void) {
        return s_wiimote->error;
}

uint32_t Wiimote::getButtons(void) {
        return WPAD_ButtonsHeld(WPAD_CHAN_0);
}
bool Wiimote::getPointer(float* x, float* y) {
    WPADData* data = WPAD_Data(WPAD_CHAN_0);

    if (!data || data->err != WPAD_ERR_NONE)
        return false;

    if (!(data->data_present & WPAD_DATA_IR))
        return false;

    *x = (float)data->ir.x;
    *y = (float)data->ir.y;

    return true;
}


static inline void calcWiiAxis(int16_t val, uint32_t *bits, const uint32_t posbit, const uint32_t negbit)
{
    const float MID_THRESHOLD_PERCENT = 20.0f;

    const int16_t deadzone = (int16_t)(32767.0f * (MID_THRESHOLD_PERCENT / 100.0f));

    if ((val < 0) && ((-val) > deadzone))
        *bits |= negbit;
    else if ((val > 0) && (val > deadzone))
        *bits |= posbit;
}

static inline int16_t convertNunchukAxis(uint8_t pos, uint8_t min, uint8_t center, uint8_t max)
{
    float normalized = 0.0f;

    if (pos > center && max > center)
    {
        normalized = (float)(pos - center) / (float)(max - center);
    }
    else if (pos < center && center > min)
    {
        normalized = -(float)(center - pos) / (float)(center - min);
    }

    // Clamp to SDL's normalized axis range.
    if (normalized > 1.0f)
        normalized = 1.0f;
    else if (normalized < -1.0f)
        normalized = -1.0f;

    return (int16_t)(normalized * 32767.0f);
}


bool Wiimote::getNunchuck(uint32_t* axis, const uint32_t x_pos, const uint32_t x_neg, const uint32_t y_pos, const uint32_t y_neg) {

        WPADData* data = WPAD_Data(WPAD_CHAN_0);
        if(!data){
                *axis = 0;
                return false;
        }
        if (data->exp.type != WPAD_EXP_NUNCHUK){
                *axis = 0;
                return false;
        }

        const auto& js = data->exp.nunchuk.js;

        // Convert raw Nunchuk coordinates to SDL-compatible Sint16.
        int16_t x = convertNunchukAxis(
                js.pos.x, js.min.x, js.center.x, js.max.x);

        int16_t y = convertNunchukAxis(
                js.pos.y, js.min.y, js.center.y, js.max.y);

        // SDL convention: up is negative Y.
        y = -y;

        //Log(LOG_TYPE::LOG_DEBUG, "Nunchuk raw: X=%u Y=%u | SDL: X=%d Y=%d", js.pos.x, js.pos.y, x, y);

        // Translate into RSPiX directional axis bits.
        calcWiiAxis(x, axis, x_pos, x_neg);
        calcWiiAxis(y, axis, y_pos, y_neg);

        //Log(LOG_TYPE::LOG_DEBUG, "Nunchuk encoded axes = %u", *axis);

        return true;

}

int32_t Wiimote::scanWiimote(void) {
        int ret = WPAD_ScanPads();

        if(ret < 0){
                s_wiimote->error = ret;
        }
        return ret;
}

