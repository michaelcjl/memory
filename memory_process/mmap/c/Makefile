CC = gcc
CFLAGS = -Wall -Wextra -O2 -g -pthread -D_GNU_SOURCE
LDFLAGS = -pthread

# 目标
TARGET = mmap_demo
LIBRARY = libmmapwrapper.a

# 源文件
SRCS = mmap_wrapper.c example.c
OBJS = $(SRCS:.c=.o)
LIB_OBJS = mmap_wrapper.o

# 默认目标
all: $(TARGET)

# 主程序
$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# 静态库
$(LIBRARY): $(LIB_OBJS)
	ar rcs $@ $^

# 编译规则
%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# 清理
clean:
	rm -f $(TARGET) $(LIBRARY) $(OBJS)
	rm -f test_data.bin advanced_test.bin

# 安装库和头文件
install: $(LIBRARY)
	cp $(LIBRARY) /usr/local/lib/
	cp mmap_wrapper.h /usr/local/include/

# 卸载
uninstall:
	rm -f /usr/local/lib/$(LIBRARY)
	rm -f /usr/local/include/mmap_wrapper.h

# 运行测试
test: $(TARGET)
	./$(TARGET)

# 内存检查
memcheck: $(TARGET)
	valgrind --leak-check=full --show-leak-kinds=all ./$(TARGET)

# 代码分析
analyze: clean
	scan-build make

.PHONY: all clean install uninstall test memcheck analyze