#!/bin/sh

# ကြိမ်ရေ သတ်မှတ်ရန်
RUNS=100
MODULE="alloc_test.ko"
LOGFILE="bench_results.txt"

echo "Starting Micro-benchmark Automation for $RUNS runs..."
echo "Results will be saved to $LOGFILE"

# Log file အဟောင်းရှိရင် ရှင်းလင်းပါ
> $LOGFILE

for i in $(seq 1 $RUNS); do
    echo "--- Run $i ---" | tee -a $LOGFILE
    
    # Module ကို Load လုပ်ပါ
    insmod $MODULE
    
    # dmesg မှ နောက်ဆုံးထွက်သော ရလဒ်များကို ယူပြီး Log File သို့ ထည့်ပါ
    # "Average" ဆိုသည့် စာသားပါသော လိုင်းများကိုသာ ရွေးထုတ်ပါမည်
    dmesg | tail -n 10 | grep "Average" | tee -a $LOGFILE
    
    # နေရာလွတ်ပြန်ရအောင် Module ကို ပြန်ဖြုတ်ပါ
    rmmod alloc_test
    
    # Kernel Ring Buffer (dmesg) ကို ရှင်းလင်းပါ (နောက်တစ်ခေါက် run လျှင် ရောမသွားစေရန်)
    dmesg -c > /dev/null
    
    # အနည်းငယ် စောင့်ပါ (optional)
    sleep 1
done

echo "Benchmark completed. Check $LOGFILE for results."
