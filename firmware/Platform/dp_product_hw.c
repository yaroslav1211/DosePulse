#include "dp_ao.h"
#include "dp_i2c_gpio.h"
#include "main.h"
#include <string.h>

static ADC_HandleTypeDef adc;
static uint32_t mask_hx, cut_at;
static uint8_t tx[1024];
static volatile unsigned tx_head, tx_tail;
static bool reply_state;
static volatile bool reset_pending;
void dp_reset_after_tx(void) {
    reset_pending=true;
    USART2->CR1|=USART_CR1_TCIE;
}

uint32_t dp_now(void) { return HAL_GetTick(); }
uint32_t dp_clock_us(void) {
    uint32_t ms, counter;
    do {
        ms = HAL_GetTick();
        counter = SysTick->VAL;
    } while (HAL_GetTick() != ms);
    return ms * 1000u + (SysTick->LOAD - counter) / (SystemCoreClock / 1000000u);
}
static void wait_us(void *ctx,uint32_t us) {
    (void)ctx;
    uint16_t start=TIM3->CNT;
    while((uint16_t)(TIM3->CNT-start)<us){}
}
static int hx_read_pin(void *ctx) {
    (void)ctx;
    return HAL_GPIO_ReadPin(GPIOA,GPIO_PIN_1)==GPIO_PIN_SET;
}
static void hx_sck(void *ctx,int high) {
    (void)ctx;
    if(high){mask_hx=__get_PRIMASK();__disable_irq();GPIOA->BSRR=GPIO_PIN_8;}
    else {GPIOA->BRR=GPIO_PIN_8;__set_PRIMASK(mask_hx);}
}
static dp_bus sensor_bus={0,dp_i2c_gpio_read,dp_i2c_gpio_write,hx_read_pin,hx_sck,wait_us};
dp_bus *dp_sensor_bus(void) { return &sensor_bus; }

static uint8_t exchange(void *ctx,uint8_t data) {
    (void)ctx;
    if(cut_at && --cut_at==0)NVIC_SystemReset();
    uint8_t result=0;
    for(unsigned i=0;i<8;++i) {
        GPIOB->BSRR=(data&0x80u)?GPIO_PIN_5:((uint32_t)GPIO_PIN_5<<16);
        data<<=1;
        wait_us(0,2);
        GPIOB->BSRR=GPIO_PIN_3;
        wait_us(0,2);
        result=(uint8_t)((result<<1)|((GPIOB->IDR & GPIO_PIN_4)!=0));
        GPIOB->BRR=GPIO_PIN_3;
    }
    return result;
}
static void select_card(void *ctx,int selected) {
    (void)ctx;
    HAL_GPIO_WritePin(GPIOA,GPIO_PIN_4,selected?GPIO_PIN_RESET:GPIO_PIN_SET);
}
static dp_spi card_bus={0,exchange,select_card,0};
dp_spi *dp_card_bus(void) { return &card_bus; }
void dp_arm_powercut(unsigned remaining_bytes) { cut_at=remaining_bytes; }
void dp_adc_arm(void) {
    GPIOB->BSRR=GPIO_PIN_0;
    HAL_ADC_Start(&adc);
}
bool dp_adc_take(uint16_t *out) {
    if(!__HAL_ADC_GET_FLAG(&adc,ADC_FLAG_EOC))return false;
    *out=(uint16_t)HAL_ADC_GetValue(&adc);
    GPIOB->BRR=GPIO_PIN_0;
    return true;
}
void dp_marker(unsigned channel,bool value) {
    static uint16_t const pins[]={GPIO_PIN_6,GPIO_PIN_9,GPIO_PIN_10};
    HAL_GPIO_WritePin(GPIOA,pins[channel],value?GPIO_PIN_SET:GPIO_PIN_RESET);
}
void dp_response_edge(void) {
    reply_state=!reply_state;
    HAL_GPIO_WritePin(GPIOA,GPIO_PIN_7,reply_state?GPIO_PIN_SET:GPIO_PIN_RESET);
}
bool dp_uart_enqueue(char const *data,unsigned len) {
    /* Single producer, single IRQ consumer. Publish the whole line after copying. */
    unsigned head=tx_head;
    if(len>((tx_tail-head-1u)&(sizeof(tx)-1u)))return false;
    for(unsigned i=0;i<len;++i){tx[head]=(uint8_t)data[i];head=(head+1u)&(sizeof(tx)-1u);}
    uint32_t mask=__get_PRIMASK();
    __disable_irq();
    __DMB();
    tx_head=head;
    USART2->CR1|=USART_CR1_TXEIE_TXFNFIE;
    __set_PRIMASK(mask);
    return true;
}
void USART2_IRQHandler(void) {
    BaseType_t woken=pdFALSE;
    uint32_t status=USART2->ISR;
    uint32_t error=status&(USART_ISR_ORE|USART_ISR_FE|USART_ISR_NE|USART_ISR_PE);
    if(error)USART2->ICR=USART_ICR_ORECF|USART_ICR_FECF|USART_ICR_NECF|USART_ICR_PECF;
    if(status&USART_ISR_RXNE_RXFNE)dp_rx_byte_isr((uint8_t)USART2->RDR,error!=0,&woken);
    else if(error)dp_rx_byte_isr(0,true,&woken);
    if((status&USART_ISR_TXE_TXFNF) && (USART2->CR1&USART_CR1_TXEIE_TXFNFIE)){
        if(tx_tail!=tx_head){
            USART2->TDR=tx[tx_tail];
            tx_tail=(tx_tail+1u)&(sizeof(tx)-1u);
        }
        if(tx_tail==tx_head)USART2->CR1&=~USART_CR1_TXEIE_TXFNFIE;
    }
    if(reset_pending && tx_tail==tx_head && (USART2->ISR&USART_ISR_TC))NVIC_SystemReset();
    portYIELD_FROM_ISR(woken);
}
void dp_uart_irq_enable(void) {
    HAL_NVIC_SetPriority(USART2_IRQn,1,0);
    USART2->CR3|=USART_CR3_EIE;
    USART2->CR1|=USART_CR1_RXNEIE_RXFNEIE;
    HAL_NVIC_EnableIRQ(USART2_IRQn);
}
void dp_sensor_hw_init(void) {
    __HAL_RCC_TIM3_CLK_ENABLE();
    TIM3->PSC=47;TIM3->ARR=65535;TIM3->EGR=TIM_EGR_UG;TIM3->SR=0;TIM3->CR1=TIM_CR1_CEN;
    GPIO_InitTypeDef g={0};
    g.Mode=GPIO_MODE_OUTPUT_PP;g.Speed=GPIO_SPEED_FREQ_HIGH;
    g.Pin=GPIO_PIN_4|GPIO_PIN_6|GPIO_PIN_7|GPIO_PIN_8|GPIO_PIN_9|GPIO_PIN_10;
    HAL_GPIO_Init(GPIOA,&g);GPIOA->BSRR=GPIO_PIN_4;GPIOA->BRR=GPIO_PIN_8;
    g.Pin=GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_5;HAL_GPIO_Init(GPIOB,&g);
    g.Mode=GPIO_MODE_INPUT;g.Pull=GPIO_PULLUP;g.Pin=GPIO_PIN_4;HAL_GPIO_Init(GPIOB,&g);
    g.Pin=GPIO_PIN_1;HAL_GPIO_Init(GPIOA,&g);HAL_NVIC_DisableIRQ(EXTI0_1_IRQn);
    g.Mode=GPIO_MODE_ANALOG;g.Pull=GPIO_NOPULL;g.Pin=GPIO_PIN_0;HAL_GPIO_Init(GPIOA,&g);
    __HAL_RCC_ADC_CLK_ENABLE();
    adc.Instance=ADC1;adc.Init.ClockPrescaler=ADC_CLOCK_SYNC_PCLK_DIV4;
    adc.Init.Resolution=ADC_RESOLUTION_12B;adc.Init.DataAlign=ADC_DATAALIGN_RIGHT;
    adc.Init.ScanConvMode=ADC_SCAN_DISABLE;adc.Init.EOCSelection=ADC_EOC_SINGLE_CONV;
    adc.Init.NbrOfConversion=1;adc.Init.ExternalTrigConv=ADC_SOFTWARE_START;
    adc.Init.ExternalTrigConvEdge=ADC_EXTERNALTRIGCONVEDGE_NONE;adc.Init.Overrun=ADC_OVR_DATA_PRESERVED;
    adc.Init.SamplingTimeCommon1=ADC_SAMPLETIME_79CYCLES_5;
    if(HAL_ADC_Init(&adc)!=HAL_OK || HAL_ADCEx_Calibration_Start(&adc)!=HAL_OK)Error_Handler();
    ADC_ChannelConfTypeDef ch={0};
    ch.Channel=ADC_CHANNEL_0;ch.Rank=ADC_REGULAR_RANK_1;ch.SamplingTime=ADC_SAMPLINGTIME_COMMON_1;
    if(HAL_ADC_ConfigChannel(&adc,&ch)!=HAL_OK)Error_Handler();
    dp_i2c_gpio_start();
}
