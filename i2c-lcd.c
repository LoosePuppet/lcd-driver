#include <linux/module.h>
#include <linux/init.h>
#include <linux/i2c.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>

#include "i2c-lcd.h"

#define DEVICE_NAME "i2c_lcd_dev"
#define DEVICE_ADDR 0x3f
#define BUF_SIZE 128

struct lcd_dev {
    char *buffer;
    struct i2c_client *lcd;
    struct cdev cdev;
    struct class *dev_class;
    struct device *dev;
    struct gpio_desc *led_gpiod;
    struct timer_list mytimer;
    dev_t chdev;
    struct mutex lock;
    int pos;
    int timer;
};

static struct i2c_board_info lcd_screen_info = {
    I2C_BOARD_INFO(DEVICE_NAME, DEVICE_ADDR),
};

int pulse(struct i2c_client *client, __u8 data)
{
    if(i2c_smbus_write_byte(client, data|En|LCD_BACKLIGHT))
        return 1;
    udelay(1);
    if(i2c_smbus_write_byte(client, (data & ~En)|LCD_BACKLIGHT))
        return 1;
    udelay(50);
    return 0;
}

int write4bits(struct i2c_client *client, __u8 data)
{
    return i2c_smbus_write_byte(client, data|LCD_BACKLIGHT) | pulse(client, data);
}

int send(struct i2c_client *client, __u8 data, __u8 mode)
{
    
    __u8 highb = data&0xF0;
    __u8 lowb = (data << 4)&0xF0;
    return write4bits(client, highb|mode) | write4bits(client, lowb|mode);
}

int lcd_print(struct i2c_client *client, char *text, int off)
{
    int len = strlen(text);
    int end = (off+16 < len) ? off+16 : len;
    pr_info("Text: %s End of line %d, off+15: %d, len: %d", text, end, (off+15), len);
    for(int i = off; i < end; i++){
        if(send(client, text[i], Rs)){
            pr_err("Failed to send character\n");
            return -EIO;
        }
    }
    return 0;
}

int lcd_clear(struct i2c_client *client)
{
    if(send(client, LCD_DISPLAYCONTROL | LCD_DISPLAYON | LCD_CURSORON | LCD_BLINKON, 0)){
        pr_info("Clear fail\n");
        return -EIO;
    }
    if(send(client, LCD_CLEARDISPLAY, 0)){
        pr_info("Clear fail\n");
        return -EIO;
    }
    udelay(2000);

    if(lcd_print(client, "                ", 0))
        return -EIO;

    if(send(client, LCD_DISPLAYCONTROL | LCD_DISPLAYON | LCD_CURSORON | LCD_BLINKON, 0)){
        pr_info("Clear fail\n");
        return -EIO;
    }
    if(send(client, LCD_CLEARDISPLAY, 0)){
        pr_info("Clear fail\n");
        return -EIO;
    }
    udelay(2000);
    return 0;
}

static int lcd_init(struct i2c_client *client)
{
    if(write4bits(client, 0x03<<4)){
        pr_err("Failed to start sending data to lcd\n");
        return -EFAULT;
    }
    udelay(4500);
    if(write4bits(client, 0x03<<4)){
        pr_err("Failed to send more data to lcd\n");
        return -EFAULT;
    }
    udelay(4500);
    if(write4bits(client, 0x03<<4)){
        pr_err("Failed to send more data to lcd\n");
        return -EFAULT;
    }
    udelay(150);
    if(write4bits(client, 0x02<<4)){
        pr_err("Failed to set lcd to 4 bit mode\n");
        return -EFAULT;
    }
    if(send(client, LCD_FUNCTIONSET | LCD_1LINE | LCD_5x8DOTS | LCD_4BITMODE, 0)){
        pr_err("Failed to set functions\n");
        return -EFAULT;
    }
    if(send(client, LCD_DISPLAYCONTROL | LCD_DISPLAYON | LCD_CURSORON | LCD_BLINKON, 0)){
        pr_err("Failed to configure disply\n");
        return -EFAULT;
    }
    if(send(client, LCD_CLEARDISPLAY, 0)){
        pr_err("Failed to clear screen\n");
        return -EFAULT;
    }
    if(send(client, LCD_ENTRYMODESET | LCD_ENTRYLEFT, 0)){
        pr_err("Failed to set cursor movement\n");
        return -EFAULT;
    }
    return 0;
}

static int lcd_open(struct inode *inode, struct file *flip)
{
    struct lcd_dev *ldev = container_of(inode->i_cdev, struct lcd_dev, cdev);
    flip->private_data = ldev;
    return 0;
}

static int lcd_release(struct inode *inode, struct file *flip)
{
    int ret = 0;
    mdelay(3000);
    struct lcd_dev *ldev = (struct lcd_dev *)flip->private_data;
    int len = strlen(ldev->buffer);
    while(ldev->pos + 16 < len){
        ldev->pos += 8;
        if(lcd_clear(ldev->lcd))
            return -EIO;
        if(lcd_print(ldev->lcd, ldev->buffer, ldev->pos))
            return -EIO;
        mdelay(3000);
    }
    if(lcd_clear(ldev->lcd))
        return -EIO;
    if(lcd_print(ldev->lcd, ldev->buffer, 0))
        return -EIO;

    return 0;
}

static ssize_t lcd_read(struct file *flip, char __user *user_buffer, size_t size, loff_t *offset)
{
    return 0;
}

static ssize_t lcd_write(struct file *flip, const char __user *user_buffer, size_t size, loff_t *offset)
{
    struct lcd_dev *ldev = (struct lcd_dev *)flip->private_data;
    if(size > BUF_SIZE){
        pr_err("User sent more data than buffer cap\n");
        return -EFAULT;
    }

    mutex_lock(&ldev->lock);
    ldev->pos = 0;
    memset(ldev->buffer, 0, BUF_SIZE-1);
    if(copy_from_user(ldev->buffer, user_buffer, size)){
        pr_err("Failed to copy from buffer\n");
        goto r_bad_copy;
    }
    char *ptr = NULL;
    if(!(ptr = strchr(ldev->buffer, '\n'))){

    } else {
        *ptr = '\0';
    }
    if(size > 16){
        pr_info("Timer started\n");
        //mod_timer(&ldev->mytimer, jiffies + msecs_to_jiffies(6000));
        ldev->timer = 1;
    } else if(ldev->timer != 0) {
        pr_info("Timer removed\n");
        //del_timer(&ldev->mytimer);
        ldev->timer = 0;
    }
    lcd_clear(ldev->lcd);
        lcd_print(ldev->lcd, ldev->buffer, 0);
    goto r_good;

r_bad_copy:
    mutex_unlock(&ldev->lock);
    return -EINVAL;
r_good:
    mutex_unlock(&ldev->lock);
    return size;
}

void timer_callback(struct timer_list *data)
{
    struct lcd_dev *ldev = from_timer(ldev, data, mytimer);

    mutex_lock(&ldev->lock);
    int len = strlen(ldev->buffer);
    pr_info("Timer Done\n");
    //lcd_clear(ldev->lcd);
    /*ldev->pos += 8;
    if(ldev->pos > len)
        ldev->pos = 0;
    lcd_print(ldev->lcd, ldev->buffer, ldev->pos);*/
    //mod_timer(&ldev->mytimer, jiffies + msecs_to_jiffies(3000));
    mutex_unlock(&ldev->lock);
}

static struct file_operations fops = {
    .owner = THIS_MODULE,
    .read = lcd_read,
    .write = lcd_write,
    .open = lcd_open,
    .release = lcd_release,
};

static int lcd_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
    struct lcd_dev *ldev;
    ldev = kzalloc(sizeof(*ldev), GFP_KERNEL);
    ldev->lcd = client;
    lcd_init(ldev->lcd);
    ldev->pos = 0;
    ldev->buffer = kzalloc(sizeof(char)*BUF_SIZE, GFP_KERNEL);
    i2c_set_clientdata(ldev->lcd, ldev);

    if(alloc_chrdev_region(&ldev->chdev, 0, 1, "lcd_dev") < 0){
        pr_err("Cannont alloc a major number\n");
        goto r_unreg;
    }

    cdev_init(&ldev->cdev, &fops);

    if(cdev_add(&ldev->cdev, ldev->chdev, 1) < 0){
        pr_err("Cannot add device\n");
        goto r_del;
    }

    if(IS_ERR(ldev->dev_class = class_create(THIS_MODULE, "lcd_class"))){
        pr_err("Cannot create struct class\n");
        goto r_class;
    }


    if(IS_ERR(device_create(ldev->dev_class, NULL, ldev->chdev, NULL, "lcd_device"))){
        pr_err("Cannot create device\n");
        goto r_device;
    }
    timer_setup(&ldev->mytimer, timer_callback, 0);
    return 0;

r_device:
    device_destroy(ldev->dev_class, ldev->chdev);
r_class:
    class_destroy(ldev->dev_class);
r_del:
    cdev_del(&ldev->cdev);
r_unreg:
    unregister_chrdev_region(ldev->chdev, 1);
    return -EINVAL;
}

static int lcd_remove(struct i2c_client *client)
{
    pr_info("LCD removed\n");
    return 0;
}

static const struct i2c_device_id my_i2c_id[] = {
    {DEVICE_NAME, 0},
    {}
};

static struct i2c_driver custom_driver = {
    .driver = {
        .name = DEVICE_NAME,
    },
    .probe = lcd_probe,
    .remove = lcd_remove,
    .id_table = my_i2c_id,
};

static int __init lcd_driver_init(void)
{
    struct i2c_adapter *lcd_adap = i2c_get_adapter(1);
    struct i2c_client *lcd_screen = i2c_new_client_device(lcd_adap, &lcd_screen_info);
    i2c_add_driver(&custom_driver);
    pr_info("Device added\n");
    return 0;
}

static void __exit lcd_driver_exit(void)
{
    i2c_del_driver(&custom_driver);
}

MODULE_DEVICE_TABLE(i2c, my_i2c_id);

module_init(lcd_driver_init);
module_exit(lcd_driver_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Tel dev");
MODULE_DESCRIPTION("I2C dev test");