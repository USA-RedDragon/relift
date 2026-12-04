package main

import (
	"fmt"
	"time"
)

func main() {
	start := time.Now()
	tick := time.NewTicker(10 * time.Millisecond)
	defer tick.Stop()
	for n := 0; n < 8; n++ {
		<-tick.C
	}
	fmt.Println("ticks at least 8:", time.Since(start) >= 70*time.Millisecond)

	res := make(chan string)
	release := make(chan struct{})
	go func() {
		<-release
		res <- "slow"
	}()
	select {
	case r := <-res:
		fmt.Println("got", r)
	case <-time.After(5 * time.Millisecond):
		fmt.Println("timed out first")
	}
	close(release)
	fmt.Println("then", <-res)

	t := time.NewTimer(time.Hour)
	fmt.Println("stopped:", t.Stop())
	t.Reset(5 * time.Millisecond)
	<-t.C
	fmt.Println("reset fired")

	fired := make(chan int, 3)
	time.AfterFunc(8*time.Millisecond, func() {
		fired <- 1
		time.AfterFunc(8*time.Millisecond, func() {
			fired <- 2
			time.AfterFunc(8*time.Millisecond, func() { fired <- 3 })
		})
	})
	fmt.Println("order:", <-fired, <-fired, <-fired)

	fmt.Println("elapsed sane:", time.Since(start) >= 100*time.Millisecond)
}
