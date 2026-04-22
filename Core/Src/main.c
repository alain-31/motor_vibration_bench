#include "stm32f3xx.h"
#include <stdint.h>

/*
 * STM32F303RE bare-metal ADXL345 SPI + UART test with timeouts
 *
 * ADXL345 wiring (SPI mode):
 *   PA4  -> CS
 *   PA5  -> SCL  (SPI1_SCK, AF5)
 *   PA6  <- SDO  (SPI1_MISO, AF5)
 *   PA7  -> SDA  (SPI1_MOSI, AF5)
 *   3.3V -> VCC
 *   GND  -> GND
 *
 * UART2:
 *   PA2 -> TX (AF7)
 *   PA3 -> RX (AF7)
 *   115200 baud
 *
 * Debug LED:
 *   PC8 as GPIO output (external LED if wired)
 *
 * Behavior:
 *   - Prints boot banner
 *   - Reads ADXL345 DEVID with timeout-protected SPI
 *   - Prints explicit timeout diagnostics
 *   - If DEVID is 0xE5, initializes sensor and prints X/Y/Z
 */

static volatile uint32_t g_ms_ticks = 0;

static volatile uint8_t  g_devid = 0x00;
static volatile int16_t  g_x = 0;
static volatile int16_t  g_y = 0;
static volatile int16_t  g_z = 0;

/* ----------------------------- Time base ----------------------------- */

void SysTick_Handler(void)
{
    g_ms_ticks++;
}

static void systick_init(void)
{
    SysTick->LOAD = 8000U - 1U; /* 1 ms @ 8 MHz */
    SysTick->VAL  = 0U;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk |
                    SysTick_CTRL_TICKINT_Msk   |
                    SysTick_CTRL_ENABLE_Msk;
}

static void delay_ms(uint32_t ms)
{
    uint32_t start = g_ms_ticks;
    while ((g_ms_ticks - start) < ms)
    {
        /* wait */
    }
}

/* ----------------------------- LED ----------------------------- */

static void led_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOCEN;

    GPIOC->MODER &= ~(3U << (8U * 2U));
    GPIOC->MODER |=  (1U << (8U * 2U));
    GPIOC->OTYPER &= ~(1U << 8U);
    GPIOC->PUPDR  &= ~(3U << (8U * 2U));
}

static void led_on(void)
{
    GPIOC->BSRR = (1U << 8U);
}

static void led_off(void)
{
    GPIOC->BSRR = (1U << (8U + 16U));
}

static void led_toggle(void)
{
    GPIOC->ODR ^= (1U << 8U);
}

/* ----------------------------- UART2 ----------------------------- */

static void uart2_gpio_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;

    /* PA2 TX, PA3 RX -> AF7 */
    GPIOA->MODER &= ~((3U << (2U * 2U)) | (3U << (3U * 2U)));
    GPIOA->MODER |=  ((2U << (2U * 2U)) | (2U << (3U * 2U)));

    GPIOA->AFR[0] &= ~((0xFU << (2U * 4U)) | (0xFU << (3U * 4U)));
    GPIOA->AFR[0] |=  ((7U   << (2U * 4U)) | (7U   << (3U * 4U)));

    GPIOA->OSPEEDR |= ((3U << (2U * 2U)) | (3U << (3U * 2U)));
}

static void uart2_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_USART2EN;

    /* 8 MHz / 115200 ≈ 69.44 -> BRR = 69 */
    USART2->BRR = 69U;
    USART2->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

static void uart2_write_char(char c)
{
    while ((USART2->ISR & USART_ISR_TXE) == 0U)
    {
        /* wait */
    }
    USART2->TDR = (uint8_t)c;
}

static void uart2_write_str(const char *s)
{
    while (*s != '\0')
    {
        uart2_write_char(*s++);
    }
}

static void uart2_write_u32(uint32_t v)
{
    char buf[10];
    int i = 0;

    if (v == 0U)
    {
        uart2_write_char('0');
        return;
    }

    while (v > 0U)
    {
        buf[i++] = (char)('0' + (v % 10U));
        v /= 10U;
    }

    while (i > 0)
    {
        uart2_write_char(buf[--i]);
    }
}

static void uart2_write_i32(int32_t v)
{
    if (v < 0)
    {
        uart2_write_char('-');
        uart2_write_u32((uint32_t)(-v));
    }
    else
    {
        uart2_write_u32((uint32_t)v);
    }
}

static void uart2_write_hex8(uint8_t v)
{
    const char hex[] = "0123456789ABCDEF";
    uart2_write_char(hex[(v >> 4) & 0x0F]);
    uart2_write_char(hex[v & 0x0F]);
}

/* ----------------------------- SPI1 GPIO ----------------------------- */

static void gpio_spi1_init(void)
{
    RCC->AHBENR |= RCC_AHBENR_GPIOAEN;

    /* PA4 as GPIO output for CS */
    GPIOA->MODER &= ~(3U << (4U * 2U));
    GPIOA->MODER |=  (1U << (4U * 2U));
    GPIOA->OTYPER &= ~(1U << 4U);
    GPIOA->OSPEEDR |= (3U << (4U * 2U));
    GPIOA->BSRR = (1U << 4U); /* CS idle high */

    /* PA5/PA6/PA7 as AF5 for SPI1 */
    GPIOA->MODER &= ~((3U << (5U * 2U)) |
                      (3U << (6U * 2U)) |
                      (3U << (7U * 2U)));
    GPIOA->MODER |=  ((2U << (5U * 2U)) |
                      (2U << (6U * 2U)) |
                      (2U << (7U * 2U)));

    GPIOA->AFR[0] &= ~((0xFU << (5U * 4U)) |
                       (0xFU << (6U * 4U)) |
                       (0xFU << (7U * 4U)));
    GPIOA->AFR[0] |=  ((5U << (5U * 4U)) |
                       (5U << (6U * 4U)) |
                       (5U << (7U * 4U)));

    GPIOA->OSPEEDR |= ((3U << (5U * 2U)) |
                       (3U << (6U * 2U)) |
                       (3U << (7U * 2U)));

    GPIOA->PUPDR &= ~((3U << (5U * 2U)) |
                      (3U << (6U * 2U)) |
                      (3U << (7U * 2U)));
}

/* ----------------------------- SPI1 Core ----------------------------- */

static void spi1_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_SPI1EN;

    SPI1->CR1 = 0U;
    SPI1->CR2 = 0U;

    /*
     * F303 SPI:
     * - master
     * - software NSS
     * - mode 3 for ADXL345
     * - 8-bit data size
     * - FRXTH set for 8-bit RXNE behavior
     * - slow baud rate for bring-up
     */
    SPI1->CR1 =
        SPI_CR1_MSTR |
        SPI_CR1_SSM  |
        SPI_CR1_SSI  |
        SPI_CR1_CPOL |
        SPI_CR1_CPHA |
        SPI_CR1_BR_1 |
        SPI_CR1_BR_0;   /* fPCLK / 64 */

    SPI1->CR2 =
        SPI_CR2_FRXTH |
        (7U << SPI_CR2_DS_Pos);   /* DS = 0b0111 => 8-bit */

    SPI1->CR1 |= SPI_CR1_SPE;
}

static inline void adxl_cs_low(void)
{
    GPIOA->BSRR = (1U << (4U + 16U));
}

static inline void adxl_cs_high(void)
{
    GPIOA->BSRR = (1U << 4U);
}

static int spi1_transfer_timeout(uint8_t tx, uint8_t *rx, uint32_t timeout_ms)
{
    uint32_t start = g_ms_ticks;

    while ((SPI1->SR & SPI_SR_TXE) == 0U)
    {
        if ((g_ms_ticks - start) >= timeout_ms)
        {
            return -1; /* TXE timeout */
        }
    }

    *((volatile uint8_t *)&SPI1->DR) = tx;

    start = g_ms_ticks;
    while ((SPI1->SR & SPI_SR_RXNE) == 0U)
    {
        if ((g_ms_ticks - start) >= timeout_ms)
        {
            return -2; /* RXNE timeout */
        }
    }

    *rx = *((volatile uint8_t *)&SPI1->DR);
    return 0;
}

/* ----------------------------- ADXL345 ----------------------------- */

#define ADXL345_REG_DEVID        0x00U
#define ADXL345_REG_BW_RATE      0x2CU
#define ADXL345_REG_POWER_CTL    0x2DU
#define ADXL345_REG_DATA_FORMAT  0x31U
#define ADXL345_REG_DATAX0       0x32U

#define ADXL345_DEVID_VALUE      0xE5U

static int adxl345_write_reg(uint8_t reg, uint8_t value)
{
    uint8_t dummy = 0;
    int rc;

    adxl_cs_low();

    rc = spi1_transfer_timeout((uint8_t)(reg & 0x3FU), &dummy, 10U);
    if (rc != 0)
    {
        adxl_cs_high();
        return rc;
    }

    rc = spi1_transfer_timeout(value, &dummy, 10U);
    adxl_cs_high();

    return rc;
}

static int adxl345_read_reg(uint8_t reg, uint8_t *value)
{
    uint8_t dummy = 0;
    int rc;

    adxl_cs_low();

    rc = spi1_transfer_timeout((uint8_t)(reg | 0x80U), &dummy, 10U);
    if (rc != 0)
    {
        adxl_cs_high();
        return rc;
    }

    rc = spi1_transfer_timeout(0x00U, value, 10U);
    adxl_cs_high();

    return rc;
}

static int adxl345_read_multi(uint8_t start_reg, uint8_t *buf, uint8_t len)
{
    uint8_t i;
    uint8_t dummy = 0;
    int rc;

    adxl_cs_low();

    rc = spi1_transfer_timeout((uint8_t)(start_reg | 0xC0U), &dummy, 10U);
    if (rc != 0)
    {
        adxl_cs_high();
        return rc;
    }

    for (i = 0; i < len; i++)
    {
        rc = spi1_transfer_timeout(0x00U, &buf[i], 10U);
        if (rc != 0)
        {
            adxl_cs_high();
            return rc;
        }
    }

    adxl_cs_high();
    return 0;
}

static int adxl345_init(void)
{
    int rc;

    rc = adxl345_write_reg(ADXL345_REG_BW_RATE, 0x0DU);   /* 800 Hz */
    if (rc != 0) return rc;

    rc = adxl345_write_reg(ADXL345_REG_DATA_FORMAT, 0x0BU); /* FULL_RES + ±16g */
    if (rc != 0) return rc;

    rc = adxl345_write_reg(ADXL345_REG_POWER_CTL, 0x08U); /* measurement mode */
    if (rc != 0) return rc;

    return 0;
}

static int adxl345_read_xyz(int16_t *x, int16_t *y, int16_t *z)
{
    uint8_t buf[6];
    int rc = adxl345_read_multi(ADXL345_REG_DATAX0, buf, 6U);
    if (rc != 0)
    {
        return rc;
    }

    *x = (int16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
    *y = (int16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
    *z = (int16_t)((uint16_t)buf[4] | ((uint16_t)buf[5] << 8));
    return 0;
}

static void report_spi_error(int rc)
{
    if (rc == -1)
    {
        uart2_write_str("SPI timeout: TXE\r\n");
    }
    else if (rc == -2)
    {
        uart2_write_str("SPI timeout: RXNE\r\n");
    }
    else
    {
        uart2_write_str("SPI error\r\n");
    }
}

/* ----------------------------- Main ----------------------------- */

int main(void)
{
    int rc;

    systick_init();
    led_init();
    uart2_gpio_init();
    uart2_init();
    gpio_spi1_init();
    spi1_init();

    delay_ms(10);

    uart2_write_str("ADXL345 SPI test\r\n");
    uart2_write_str("Pins: PA4=CS PA5=SCL PA6=SDO PA7=SDA\r\n");

    rc = adxl345_read_reg(ADXL345_REG_DEVID, (uint8_t *)&g_devid);
    if (rc != 0)
    {
        report_spi_error(rc);
        while (1)
        {
            led_toggle();
            delay_ms(100);
        }
    }

    uart2_write_str("DEVID=0x");
    uart2_write_hex8(g_devid);
    uart2_write_str("\r\n");

    if (g_devid != ADXL345_DEVID_VALUE)
    {
        uart2_write_str("ERROR: unexpected DEVID\r\n");
        while (1)
        {
            led_toggle();
            delay_ms(100);
        }
    }

    rc = adxl345_init();
    if (rc != 0)
    {
        report_spi_error(rc);
        while (1)
        {
            led_toggle();
            delay_ms(100);
        }
    }

    led_on();
    delay_ms(300);
    led_off();

    uart2_write_str("ADXL345 init OK\r\n");

    while (1)
    {
        rc = adxl345_read_xyz((int16_t *)&g_x, (int16_t *)&g_y, (int16_t *)&g_z);
        if (rc != 0)
        {
            report_spi_error(rc);
            while (1)
            {
                led_toggle();
                delay_ms(100);
            }
        }

        uart2_write_str("X=");
        uart2_write_i32((int32_t)g_x);
        uart2_write_str(" Y=");
        uart2_write_i32((int32_t)g_y);
        uart2_write_str(" Z=");
        uart2_write_i32((int32_t)g_z);
        uart2_write_str("\r\n");

        led_toggle();
        delay_ms(200);
    }
}
