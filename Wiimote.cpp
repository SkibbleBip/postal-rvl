

#include "Wiimote.h"
#include "WiiLogger.h"


Wiimote s_wiimote;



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
        Log("Successfully init GC and Wii controls");
        /// @todo determine the order of logger vs all the other static classes
        // otherwise logger may init after the static classes and then we dont get these messages
}


Wiimote::~Wiimote(void) {


}

bool Wiimote::isErrorImpl(void) {
        return error != 0;
}

bool Wiimote::isError(void) {
        return s_wiimote.isErrorImpl();
}

int32_t Wiimote::getError(void) {
        return s_wiimote.error;
}

uint32_t Wiimote::getButtons(void) {
        return WPAD_ButtonsHeld(WPAD_CHAN_0);
}
bool Wiimote::getPointer(float* x, float* y) {

}
bool Wiimote::getNunchuck(float* x, float* y) {

}

int32_t Wiimote::scanWiimote(void) {
        int ret = WPAD_ScanPads();

        if(ret < 0){
                s_wiimote.error = ret;
        }
        return ret;
}

